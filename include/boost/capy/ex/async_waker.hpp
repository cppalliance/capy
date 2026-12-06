//
// Copyright (c) 2026 Steve Gerbino
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_EX_ASYNC_WAKER_HPP
#define BOOST_CAPY_EX_ASYNC_WAKER_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/error.hpp>
#include <boost/capy/ex/executor_ref.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/results.hpp>

#include <atomic>
#include <coroutine>
#include <new>
#include <stop_token>
#include <thread>
#include <utility>

/*  async_waker implementation notes
    ===================================

    wake() must be callable from foreign threads (that is the whole
    point: the user's thread provides the timing). A waiter-side
    claimed_ flag is not enough there, because the
    waker has to dereference the waiter, and nothing would pin the
    waiter's frame between reading the pointer and claiming it.

    So the st_ atomic is the single arbiter:

        empty --arm--> arming --publish--> armed --wake/cancel CAS--> empty
                       arming --stop already requested--> empty
        empty --wake--> token --wait consumes--> empty

    Whoever wins the armed->empty CAS owns the resume and may
    dereference waiter_: the frame cannot die underneath the
    winner because the coroutine only resumes when the winner
    posts it. The loser never touches the waiter. When the stop
    callback wins, a concurrent wake retries, finds empty, and
    latches a token -- a racing wakeup is deferred, never lost.

    The stop callback is registered before the waiter enters the
    arming state, and a wake() winner destroys it before posting.
    While arming, nothing can claim the waiter: wake(), the stop
    callback and the destructor wait the few instructions it takes.
    So the waiter settles a stop requested during registration
    itself, its last touch of the waker is the publishing store,
    and the waker can die right after the wake() that claimed it.

    Serialized resumption is still required: the executor must not
    run the waiter's continuations concurrently, since a winner can
    post the waiter before its await_suspend has returned. async_event
    and async_mutex make the same assumption; it is stated explicitly
    here because wake() invites foreign threads into the picture.
*/

namespace boost {
namespace capy {

/** Hand a wakeup from any thread to one waiting coroutine, latching it if none waits.

    Use this to resume a coroutine from an external event, such as a
    timer thread. The user provides the thread and the clock, and capy
    provides the suspension point. One coroutine suspends in `wait()`;
    any thread wakes it with `wake()`.

    A wakeup with no waiter present is latched as a single pending
    token, and the next `wait()` consumes it immediately. This
    makes the wake-before-wait race benign without any lock
    protocol. Multiple wakes collapse into one token.

    @par Cancellation

    If a wakeup token is already latched (or arrives before suspension
    finishes arming), `wait()` consumes it and completes immediately
    without failing as canceled. Once armed, if the environment's stop
    token is triggered before or during the wait, the wait completes
    with `error::canceled`. A `wake()`
    that loses the race against cancellation is latched for the next
    `wait()` rather than dropped. If the waker is destroyed while a
    coroutine is suspended in `wait()`, that waiter completes with
    `error::canceled` instead (or is abandoned if its executor can no
    longer run it).

    @par Zero Allocation

    No heap allocation occurs for wait or wake operations.

    @par Thread Safety

    Distinct objects: Safe.@n
    Shared objects: `wake()` may be called from any thread.
    `wait()` must only be awaited by one coroutine at a time, and its
    continuations must never run concurrently: await `wait()` on a
    single-threaded executor or a shared @ref strand. That is the same
    serialization model as @ref async_event and @ref async_mutex.
    Awaiting `wait()` directly on a multi-threaded executor without a
    shared strand is undefined behavior. Destroying the waker requires
    that no `wake()` call is in progress or made afterward.

    This type is non-copyable and non-movable because a suspended
    waiter holds a pointer into the object.

    @par Example
    @par !example example

    @see @ref async_event, @ref async_mutex, @ref strand
*/
class async_waker
{
public:
    class wait_awaiter;

private:
    static constexpr int state_empty  = 0; // no token, no waiter
    static constexpr int state_token  = 1; // latched wakeup
    static constexpr int state_armed  = 2; // waiter suspended
    static constexpr int state_arming = 3; // waiter publishing itself

    std::atomic<int> st_{state_empty};
    wait_awaiter* waiter_ = nullptr;

    // Take the armed waiter, waiting out one still publishing itself.
    bool claim_armed() noexcept
    {
        int expected = state_armed;
        for(;;)
        {
            if(st_.compare_exchange_weak(
                expected, state_empty,
                std::memory_order_acq_rel,
                std::memory_order_acquire))
                return true;
            if(expected == state_armed)
                continue; // LCOV_EXCL_LINE spurious weak CAS failure
            if(expected != state_arming)
                return false;
            std::this_thread::yield(); // LCOV_EXCL_LINE race with a waiter still publishing itself
            expected = state_armed; // LCOV_EXCL_LINE race with a waiter still publishing itself
        }
    }

public:
    /** Suspends the caller until `wake()` runs, or resumes it with `error::canceled` on a stop request.
    */
    class wait_awaiter
    {
        friend class async_waker;

        async_waker* waker_;
        coro_chain chain_;
        executor_ref ex_;

        // Declared before stop_cb_buf_: the callback accesses
        // these members, so they must still be alive if the
        // stop_cb_ destructor blocks.
        bool canceled_ = false;
        bool active_ = false;
        bool published_ = false;

        // Set by whoever wins the armed->empty transition, before it
        // posts. A claimed waiter belongs to the executor's queue and
        // may be discarded after the waker is gone, so its destructor
        // must not touch the waker.
        std::atomic<bool> claimed_{false};

        struct cancel_fn
        {
            wait_awaiter* self_;

            void operator()() const noexcept
            {
                if(self_->waker_->claim_armed())
                {
                    self_->canceled_ = true;
                    auto ex = self_->ex_;
                    auto chain = std::move(self_->chain_);
                    self_->claimed_.store(
                        true, std::memory_order_release);
                    ex.post(std::move(chain));
                }
            }
        };

        using stop_cb_t = std::stop_callback<cancel_fn>;

        // Aligned storage for stop_cb_t. Declared last: its
        // destructor may block while the callback accesses the
        // members above.
        BOOST_CAPY_MSVC_WARNING_PUSH
        BOOST_CAPY_MSVC_WARNING_DISABLE(4324)
        alignas(stop_cb_t)
            unsigned char stop_cb_buf_[sizeof(stop_cb_t)];
        BOOST_CAPY_MSVC_WARNING_POP

        stop_cb_t& stop_cb_() noexcept
        {
            return *std::launder(
                reinterpret_cast<stop_cb_t*>(stop_cb_buf_));
        }

    public:
        /** Destroy the awaiter, leaving the waker unable to reach it.

            Destroys the stop callback if one is registered. If the awaiter
            is still armed, it also returns the waker's slot to the empty
            state, so a later `wake()` cannot dereference a destroyed
            awaiter. That case means the frame is being torn down without
            ever being resumed; a wake arriving afterward latches a token
            instead.
        */
        ~wait_awaiter()
        {
            if(published_ &&
                !claimed_.load(std::memory_order_acquire)) [[unlikely]]
            {
                // Destroyed while still armed (frame torn down
                // without resuming): deregister so a later
                // wake cannot touch the dead frame. If another
                // thread already claimed the slot, wait until it
                // finishes reading this awaiter before returning.
                int expected = state_armed;
                if(!waker_->st_.compare_exchange_strong(
                    expected, state_empty,
                    std::memory_order_acq_rel,
                    std::memory_order_acquire))
                {
                    while(!claimed_.load(std::memory_order_acquire))
                        std::this_thread::yield();
                }
            }
            if(active_)
                stop_cb_().~stop_cb_t();
            std::ignore = chain_.release_handle();
        }

        /** Construct an awaiter for the given waker.

            @param waker The waker to wait on. It must outlive the awaiter.
        */
        explicit wait_awaiter(async_waker* waker) noexcept
            : waker_(waker)
        {
        }

        /** Construct by moving.

            The moved-from awaiter is left inert: its destructor no longer
            destroys the stop callback and no longer deregisters from the
            waker.

            @pre The source has not been suspended (its `await_suspend`
            has not armed the waker).

            @param o The awaiter to move from.
        */
        wait_awaiter(wait_awaiter&& o) noexcept
            : waker_(o.waker_)
            , chain_(std::move(o.chain_))
            , ex_(o.ex_)
            , canceled_(o.canceled_)
            , active_(std::exchange(o.active_, false))
            , published_(std::exchange(o.published_, false))
            , claimed_(o.claimed_.load(std::memory_order_relaxed))
        {
        }

        /** Copy construction is disabled; an armed waiter is registered
            with the waker by address.

            @param other The awaiter that would be copied.
        */
        wait_awaiter(wait_awaiter const& other) = delete;

        /** Copy assignment is disabled; an armed waiter is registered
            with the waker by address.

            @param other The awaiter that would be assigned from.

            @return A reference to `*this`.
        */
        wait_awaiter& operator=(wait_awaiter const& other) = delete;

        /** Move assignment is disabled; an armed waiter is registered
            with the waker by address.

            @param other The awaiter that would be moved from.

            @return A reference to `*this`.
        */
        wait_awaiter& operator=(wait_awaiter&& other) = delete;

        /** Consume a latched token, completing synchronously.

            This is not a pure query: the check is a compare-exchange that
            takes the token. Calling it twice is not idempotent: the second
            call reports `false`, because the first already consumed the
            wakeup. On `true` the awaiting coroutine does not suspend.

            @return `true` if a latched wakeup token was consumed; else `false`.
        */
        bool await_ready() noexcept
        {
            int expected = state_token;
            return waker_->st_.compare_exchange_strong(
                expected, state_empty,
                std::memory_order_acq_rel,
                std::memory_order_acquire);
        }

        /** Arm the waker with the awaiting coroutine.

            This is the @ref ContextAwaitable overload of `await_suspend`.
            Unlike `async_event` and `async_mutex`, it has three outcomes,
            because a `wake()` from another thread can land in the window
            between `await_ready` and this call.

            @li A stop request is already pending on `env->stop_token`: the
                awaiter records the cancellation and does not arm.

            @li The waker's slot is no longer empty. Under the single-waiter
                precondition that means a wakeup was latched after
                `await_ready` looked, so the token is consumed here instead
                and the wait succeeds.

            @li Otherwise a stop callback is registered on
                `env->stop_token`. A stop requested during registration
                cancels the wait at once. Otherwise the awaiter suspends.
                Exactly one of `wake()`, a stop request and the waker's
                destructor then completes the wait, posting `h` through
                `env->executor`. A `wake()` that loses to a stop request
                latches its token for the next `wait()`.

            @param h The awaiting coroutine, resumed when the waker fires
            or the wait is canceled.

            @param env The execution environment. Its executor posts the
            resumption and its stop token is watched for the duration of
            the wait. It must outlive the wait.

            A returned `h` resumes the awaiting coroutine at once. A
            returned `std::noop_coroutine()` leaves the coroutine suspended
            and returns control to the resumer.

            @return `h` if the wait ended without suspending; otherwise
                `std::noop_coroutine()`.
        */
        std::coroutine_handle<>
        await_suspend(
            std::coroutine_handle<> h,
            await_context const* env) noexcept
        {
            if(env->stop_token.stop_requested())
            {
                canceled_ = true;
                return h;
            }
            chain_ = env->park(h);
            ex_ = env->executor;
            waker_->waiter_ = this;

            // Registered before publishing, so the wake() that claims
            // this waiter can deregister it before posting.
            ::new(stop_cb_buf_) stop_cb_t(
                env->stop_token, cancel_fn{this});
            active_ = true;
            published_ = true;

            int expected = state_empty;
            if(!waker_->st_.compare_exchange_strong(
                expected, state_arming,
                std::memory_order_acq_rel,
                std::memory_order_acquire))
            {
                // LCOV_EXCL_START race: a wake latched between await_ready and here
                // Single-waiter precondition: a second concurrent
                // wait would find the slot armed.
                BOOST_CAPY_ASSERT(expected == state_token);

                // A wake latched between await_ready and here;
                // consume it and resume inline.
                published_ = false;
                stop_cb_().~stop_cb_t();
                active_ = false;
                std::ignore = chain_.release_handle();
                waker_->st_.store(
                    state_empty, std::memory_order_release);
                return h;
                // LCOV_EXCL_STOP
            }

            // While arming nothing else can claim this waiter, so a stop
            // requested as the callback registered is settled here, and
            // the waker is not touched again once the waiter is armed.
            if(env->stop_token.stop_requested())
            {
                published_ = false;
                std::ignore = chain_.release_handle();
                waker_->st_.store(
                    state_empty, std::memory_order_release);
                canceled_ = true;
                return h;
            }
            waker_->st_.store(state_armed, std::memory_order_release);
            return std::noop_coroutine();
        }

        /** Complete the wait and report the outcome.

            Destroys the stop callback if one is registered and clears the
            armed bookkeeping, so the destructor does not deregister a slot
            the resumption already consumed. A wakeup is either a `wake()`
            or a token consumed inline. An `error::canceled` result means
            the stop token won the race or the waker was destroyed.

            @return `results<>` - empty if woken, or `error::canceled`
                if canceled or the waker was destroyed.
        */
        [[nodiscard]] results<> await_resume() noexcept
        {
            if(active_)
            {
                stop_cb_().~stop_cb_t();
                active_ = false;
            }
            published_ = false;
            if(canceled_)
                return {make_error_code(error::canceled)};
            return {{}};
        }
    };

    /// Construct with no token latched.
    async_waker() = default;

    /** Destroy the waker, canceling a coroutine still waiting.

        The waiter is posted to its executor to resume with
        `error::canceled`, as if its stop token had been triggered. An
        executor that can no longer run it abandons it instead, possibly
        before this destructor returns. Either way the waiter no longer
        refers to the waker.

        @pre No `wake()` call is in progress or made afterward.

        @note If posting the waiter's resumption throws, `std::terminate`
        is called.
    */
    ~async_waker()
    {
        if(claim_armed())
        {
            auto* w = waiter_;
            // The stop callback reaches into the waker; deregistering
            // it waits out one already running.
            if(w->active_)
            {
                using cb_t = wait_awaiter::stop_cb_t;
                w->stop_cb_().~cb_t();
                w->active_ = false;
            }
            w->canceled_ = true;
            auto ex = w->ex_;
            auto chain = std::move(w->chain_);
            w->claimed_.store(true, std::memory_order_release);
            ex.post(std::move(chain));
        }
    }

    /** Copy construction is disabled; an armed waiter points into the
        waker.

        @param other The waker that would be copied.
    */
    async_waker(async_waker const& other) = delete;

    /** Copy assignment is disabled; an armed waiter points into the waker.

        @param other The waker that would be assigned from.

        @return A reference to `*this`.
    */
    async_waker& operator=(async_waker const& other) = delete;

    /** Move construction is disabled; an armed waiter points into the
        waker.

        @param other The waker that would be moved from.
    */
    async_waker(async_waker&& other) = delete;

    /** Move assignment is disabled; an armed waiter points into the waker.

        @param other The waker that would be moved from.

        @return A reference to `*this`.
    */
    async_waker& operator=(async_waker&& other) = delete;

    /** Asynchronously wait until woken.

        If a token is latched, completes immediately and consumes
        it without consulting the stop token. Otherwise suspends until
        `wake()` or the stop token fires, or the waker is destroyed.

        @pre No other coroutine is currently waiting on this object; a
        coroutine woken or canceled but not yet resumed still is.

        @return An awaitable yielding `results<>` (`std::tuple<std::error_code>`),
            empty when woken or `error::canceled` if canceled or the
            waker is destroyed.
    */
    wait_awaiter wait() noexcept
    {
        return wait_awaiter{this};
    }

    /** Wake the waiter, or latch the wakeup if none waits.

        Callable from any thread. The waiter's resumption is
        posted through its executor; this call never resumes a
        coroutine inline. Multiple calls without an intervening
        `wait()` collapse into a single token. It may wait briefly
        for a waiter that is still suspending, or for a stop callback
        of the waiter that is running on another thread.

        @note If posting the waiter's resumption throws, `std::terminate`
        is called.
    */
    void wake() noexcept
    {
        for(;;)
        {
            int s = st_.load(std::memory_order_acquire);
            if(s == state_token)
                return;
            if(s == state_empty)
            {
                if(st_.compare_exchange_weak(
                    s, state_token,
                    std::memory_order_acq_rel,
                    std::memory_order_acquire))
                    return;
                continue; // LCOV_EXCL_LINE spurious weak CAS failure
            }
            // The waiter is still publishing itself; it settles in a
            // few instructions.
            if(s == state_arming)
            {
                std::this_thread::yield(); // LCOV_EXCL_LINE race with a waiter still publishing itself
                continue; // LCOV_EXCL_LINE race with a waiter still publishing itself
            }
            // armed: winning this CAS claims the waiter, whose
            // frame is pinned until we post its resumption.
            if(st_.compare_exchange_weak(
                s, state_empty,
                std::memory_order_acq_rel,
                std::memory_order_acquire))
            {
                auto* w = waiter_;
                // Nothing may reach this waker once the waiter is
                // posted; this waits out a stop callback already
                // running, which then finds the slot empty.
                using cb_t = wait_awaiter::stop_cb_t;
                w->stop_cb_().~cb_t();
                w->active_ = false;
                auto ex = w->ex_;
                auto chain = std::move(w->chain_);
                w->claimed_.store(true, std::memory_order_release);
                ex.post(std::move(chain));
                return;
            }
        } // LCOV_EXCL_LINE armed CAS lost to a stop callback or failed spuriously
    }
};

} // namespace capy
} // namespace boost

#endif
