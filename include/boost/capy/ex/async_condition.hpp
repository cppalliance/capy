//
// Copyright (c) 2025 Ruben Perez Hidalgo (rubenperez038 at gmail dot com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//

#ifndef BOOST_CAPY_EX_ASYNC_CONDITION_HPP
#define BOOST_CAPY_EX_ASYNC_CONDITION_HPP

#include <boost/capy/concept/executor.hpp>
#include <boost/capy/detail/config.hpp>
#include <boost/capy/detail/intrusive.hpp>
#include <boost/capy/error.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/results.hpp>

#include <atomic>
#include <coroutine>
#include <new>
#include <stop_token>
#include <tuple>
#include <utility>

// TODO: this is not currently part of Capy, but should be proposed in the future.
// TODO: this is unreviewed LLM code. Once we agree on direction, it needs a lot of trimming.

/*  async_condition implementation notes
    =======================================

    Same cancellation pattern as async_mutex and async_event (see
    async_mutex for the full discussion on claimed_, stop_cb lifetime,
    member ordering, and threading assumptions).

    A suspended waiter owns its coroutine chain through the coro_chain
    that await_context::park returns, and whichever of notify_one,
    notify_all, the stop callback and ~async_condition claims the
    waiter moves that chain into the post. A waiter destroyed while it
    still holds the chain is being destroyed by that chain's own
    unwind, so ~wait_awaiter disarms chain_ with release_handle rather
    than letting ~coro_chain re-enter abandon().

    No state
    --------
    The one structural difference from async_event. There is no set_
    flag. await_ready always returns false, so every wait() suspends,
    and a notify that finds no waiter does nothing at all. That is the
    classic condition variable contract: notifications are not
    remembered. It is why the caller must own the predicate and test it
    before waiting -- see the class docs.

    Why a destroyed waiter does not forward its notification
    --------------------------------------------------------
    An earlier revision had ~wait_awaiter re-issue notify_one when the
    waiter had been claimed by a notification but was destroyed before
    resuming, so the wakeup passed to the next waiter instead of being
    lost. That cost two extra awaiter flags (one_, resumed_), a second
    intrusive list to park notified waiters in so the destructor could
    reach them, and an extra loop in ~async_condition. It was removed.
    The argument, recorded because it is easy to re-derive the original
    one and put the machinery back:

    The prior art does not apply. tokio forwards in drop_notified,
    event-listener forwards on Drop, and CPython added the same to
    asyncio.Condition.wait in gh-112202. All three fix a cancellation
    racing a notification. That race cannot occur here, for two
    independent reasons:

      - claimed_ already makes the two mutually exclusive. A waiter
        receives a notification only by someone winning its claimed_
        exchange, and the stop callback acts only by winning that same
        exchange. Once a notification has been handed out, that
        waiter's stop callback is a permanent no-op: a stop request can
        never strip a notification already given.

      - There is no second suspension point. CPython's bug lives in the
        lock reacquire -- wait() consumes the notification and then
        awaits the mutex again, and cancellation strikes in that second
        await. This class has no mutex (see "Why No Mutex" in the class
        docs), so a notified waiter goes straight to await_resume,
        which returns success unconditionally.

    In Rust the two look like one problem because Drop *is*
    cancellation. Capy has both mechanisms and already arbitrates them
    with the atomic.

    What remained was frame destruction, and that happens only at
    shutdown. Once notify_one has done ex_.post(std::move(chain_)), the
    chain -- root and all -- is the work item in the executor's queue,
    and nothing else holds it. Executor Validity scopes dropping work
    entirely to after ctx.shutdown(): a running context must eventually
    run what it accepted, and a post that throws leaves the work item
    with the caller rather than dropping it. So for a conforming
    executor a notified waiter's frame dies only during shutdown --
    where every waiter the notification could be forwarded to is being
    destroyed as well, and ~async_condition separately cancels everyone
    still queued. Forwarding there bought nothing, and cost one level
    of recursion per waiter: the post that destroys a frame inline is
    reached from within the notify_one that issued it, whose
    destructor-driven forward then re-enters notify_one.

    async_mutex does forward a grant from ~lock_awaiter, and that is
    not an inconsistency: a mutex forwards to repair its own invariant,
    since a lost grant leaves it locked forever with every waiter
    stuck. A condition variable holds no state, so a dropped
    notification leaves it perfectly consistent. (async_mutex's
    unlocking_ scope guard exists to flatten exactly the recursion
    described above, which this class no longer has.)

    The residual risk, stated plainly: if Capy ever gains a way to
    destroy a running task that is not a stop request, a notification
    handed to such a task would be lost while the state that prompted
    it remains, leaving the other waiters asleep on ready work. Today
    no such path exists -- the library cancels through stop tokens, and
    the Executor concept forbids a running context from dropping work.
*/

namespace boost {
namespace capy {

/** Queues coroutines in `wait()` and resumes one or all of them on notification.

    A condition variable lets one coroutine tell others that shared
    state may have changed. Waiters suspend in `wait()` and form a FIFO
    queue; `notify_one()` resumes the longest-waiting one, and
    `notify_all()` resumes every waiter queued at the moment it runs.

    @par No Stored State

    The condition variable holds no flag. A notification delivered when
    no coroutine is waiting is discarded, not remembered, so a waiter
    that arrives afterwards still suspends. This is the contract of
    `std::condition_variable`, `java.util.concurrent.locks.Condition`
    and `asyncio.Condition`, and it is the reason the predicate belongs
    to the caller rather than to this class. Use @ref async_event when
    you want a notification to latch, or @ref async_waker when a single
    coroutine needs a wakeup that cannot be missed.

    @par Why No Mutex

    Every threaded condition variable is bound to a mutex, because the
    predicate reads shared state that another thread may be writing, and
    because without a lock the predicate test and the suspension are two
    separate steps that a writer can slip between -- the classic lost
    wakeup.

    Neither reason applies here. Capy's synchronization primitives are
    single-threaded: they run on one executor, or on a strand over a
    multi-threaded one. No other coroutine runs between the caller's
    predicate test and `await_suspend` linking the waiter into the
    queue, because nothing suspends in between. The sequence is already
    atomic with respect to every other coroutine on that executor, so
    the mutex would protect a window that does not exist.

    What the mutex cannot be dropped without is the predicate loop, and
    that requirement remains -- see below. A lock is still needed around
    state that is shared across executors or threads; use
    @ref async_mutex for that, independently of this class.

    @par Caller Obligations

    Two rules, both consequences of holding no state.

    @li **Do not suspend between testing the predicate and awaiting
        `wait()`.** A `co_await` in that window lets another coroutine
        run, change the state and notify, and the notification is lost
        because this waiter is not queued yet. Test, then await, with
        nothing suspending in between.

    @li **Re-test the predicate after every wakeup.** Resumption is
        posted to the executor rather than run inline, so other
        coroutines run between the notification and the resumption and
        may consume what prompted it. A wakeup means the state may have
        changed, never that it still holds.

    Together these give the familiar loop:

    @code
    while(! ready())
    {
        auto [ec] = co_await cv.wait();
        if(ec)
            break;  // canceled
    }
    @endcode

    @ref wait_until packages exactly this loop, and discharges both
    obligations for you; prefer it unless you need the extra coroutine
    frame it costs to go away.

    @par Cancellation

    When a coroutine is suspended in `wait()` and its stop token is
    triggered, the waiter completes with `error::canceled` and leaves
    the queue. A canceled waiter is never counted as notified:
    `notify_one()` skips it and wakes the next eligible waiter instead,
    so a cancellation racing a notification cannot swallow it.

    @par Zero Allocation

    No heap allocation occurs for wait or notify operations.

    @par Thread Safety

    Distinct objects: Safe.@n
    Shared objects: Unsafe.

    The operations are designed for single-threaded use on one
    executor. The stop callback may fire from any thread.

    This type is non-copyable and non-movable because suspended waiters
    hold intrusive pointers into the internal lists.

    @see @ref wait_until, @ref async_event, @ref async_mutex,
    @ref async_waker
*/
class async_condition
{
public:
    class wait_awaiter;

private:
    // Waiters suspended in wait(), in arrival order.
    detail::intrusive_list<wait_awaiter> waiters_;

    // Pop waiters until one is claimed, skipping those a stop callback
    // already took. Returns null when no eligible waiter remains.
    wait_awaiter* claim_one() noexcept;

public:
    /** Suspends the caller until a notification arrives, or resumes it with `error::canceled` on a stop
     * request.
     */
    class wait_awaiter : public detail::intrusive_list<wait_awaiter>::node
    {
        friend class async_condition;

        async_condition* cv_;
        coro_chain chain_;
        executor_ref ex_;

        // Declared before stop_cb_buf_: the callback accesses these
        // members, so they must still be alive if the stop_cb_
        // destructor blocks.
        std::atomic<bool> claimed_{false};
        bool canceled_ = false;
        bool active_ = false;
        detail::intrusive_list<wait_awaiter>* list_ = nullptr;

        struct cancel_fn
        {
            wait_awaiter* self_;

            void operator()() const noexcept
            {
                if (!self_->claimed_.exchange(true, std::memory_order_acq_rel))
                {
                    self_->canceled_ = true;
                    self_->ex_.post(std::move(self_->chain_));
                }
            }
        };

        using stop_cb_t = std::stop_callback<cancel_fn>;

        // Aligned storage for stop_cb_t. Declared last: its destructor
        // may block while the callback accesses the members above.
        BOOST_CAPY_MSVC_WARNING_PUSH
        BOOST_CAPY_MSVC_WARNING_DISABLE(4324)  // padded due to alignas
        alignas(stop_cb_t) unsigned char stop_cb_buf_[sizeof(stop_cb_t)];
        BOOST_CAPY_MSVC_WARNING_POP

        stop_cb_t& stop_cb_() noexcept
        {
            return *std::launder(reinterpret_cast<stop_cb_t*>(stop_cb_buf_));
        }

    public:
        /** Destroy the awaiter.

            Destroys the stop callback if one is registered and unlinks
            the awaiter from whichever list holds it, so that neither a
            notification nor the stop callback can reach a destroyed
            awaiter. A chain still held by the awaiter is disarmed
            rather than unwound: an awaiter destroyed while suspended is
            being destroyed by that chain's own unwind.

            A waiter destroyed after a notification claimed it but
            before it resumed simply drops that notification; it is not
            handed to another waiter. See the implementation notes for
            why, and for why this differs from @ref async_mutex.
        */
        ~wait_awaiter()
        {
            if (active_)
                stop_cb_().~stop_cb_t();
            if (list_)
            {
                list_->remove(this);
                list_ = nullptr;
            }
            // If this awaiter is being destroyed while still suspended,
            // the enclosing coroutine chain is already unwinding from its
            // root; disarm chain_ so ~coro_chain() does not re-enter
            // abandon().
            std::ignore = chain_.release_handle();
        }

        /** Construct an awaiter for the given condition variable.

            @param cv The condition variable to wait on. It must outlive
            the awaiter, unless the condition variable's destructor runs
            while the awaiter is suspended. The destructor then cancels
            the awaiter.
        */
        explicit wait_awaiter(async_condition* cv) noexcept : cv_(cv) {}

        /** Construct by moving.

            The moved-from awaiter is left inert: its destructor no
            longer destroys the stop callback and no longer unlinks.

            @pre The source has not been suspended (its `await_suspend`
            has not enqueued it).

            @param o The awaiter to move from.
        */
        wait_awaiter(wait_awaiter&& o) noexcept
            : detail::intrusive_list<wait_awaiter>::node(),
              cv_(o.cv_),
              chain_(std::move(o.chain_)),
              ex_(o.ex_),
              claimed_(o.claimed_.load(std::memory_order_relaxed)),
              canceled_(o.canceled_),
              active_(std::exchange(o.active_, false)),
              list_(std::exchange(o.list_, nullptr))
        {
        }

        /** Copy construction is disabled; a waiter is linked into the
            wait queue by address.

            @param other The awaiter that would be copied.
        */
        wait_awaiter(wait_awaiter const& other) = delete;

        /** Copy assignment is disabled; a waiter is linked into the
            wait queue by address.

            @param other The awaiter that would be assigned from.

            @return A reference to `*this`.
        */
        wait_awaiter& operator=(wait_awaiter const& other) = delete;

        /** Move assignment is disabled; a waiter is linked into the
            wait queue by address.

            @param other The awaiter that would be moved from.

            @return A reference to `*this`.
        */
        wait_awaiter& operator=(wait_awaiter&& other) = delete;

        /** Report whether the wait can complete without suspending.

            A condition variable stores no state, so there is never a
            notification already in hand.

            @return Always `false`.
        */
        bool await_ready() const noexcept { return false; }

        /** Enqueue the awaiting coroutine until a notification arrives.

            This is the @ref ContextAwaitable overload of
            `await_suspend`.

            If a stop request is already pending on `env->stop_token`,
            the awaiter records the cancellation and does not enqueue.

            Otherwise it stores `h` and `env->executor`, links itself
            into the wait queue, and registers a stop callback on
            `env->stop_token`. Exactly one of a notification and that
            callback posts `h` through the stored executor, whichever
            claims the waiter first. A losing stop callback does
            nothing; a losing notification moves on to the next waiter.

            @param h The awaiting coroutine, resumed on notification or
            cancellation.

            @param env The execution environment. Its executor posts the
            resumption and its stop token is watched for the duration of
            the wait. It must outlive the wait.

            @return `h` if a stop request was already pending, which
            resumes the awaiting coroutine immediately without enqueuing
            it. Otherwise `std::noop_coroutine()`, which leaves the
            coroutine suspended and returns control to the resumer.
        */
        std::coroutine_handle<> await_suspend(std::coroutine_handle<> h, await_context const* env) noexcept
        {
            if (env->stop_token.stop_requested())
            {
                canceled_ = true;
                return h;
            }
            chain_ = env->park(h);
            ex_ = env->executor;
            cv_->waiters_.push_back(this);
            list_ = &cv_->waiters_;
            ::new (stop_cb_buf_) stop_cb_t(env->stop_token, cancel_fn{this});
            active_ = true;
            return std::noop_coroutine();
        }

        /** Complete the wait and report the outcome.

            Destroys the stop callback if one is registered and unlinks
            the awaiter if it is still queued, which it is only when a
            stop callback claimed it: every other path unlinks before
            posting.

            @return An empty `results<>` on notification, or one holding
            `error::canceled` if the stop token fired first.
        */
        [[nodiscard]] results<> await_resume() noexcept
        {
            if (active_)
            {
                stop_cb_().~stop_cb_t();
                active_ = false;
            }
            if (list_)
            {
                list_->remove(this);
                list_ = nullptr;
            }
            if (canceled_)
                return {make_error_code(error::canceled)};
            return {{}};
        }
    };

    /// Construct a condition variable with no waiters.
    async_condition() = default;

    /** Copy construction is disabled; suspended waiters point into the
        internal lists.

        @param other The condition variable that would be copied.
    */
    async_condition(async_condition const& other) = delete;

    /** Copy assignment is disabled; suspended waiters point into the
        internal lists.

        @param other The condition variable that would be assigned from.

        @return A reference to `*this`.
    */
    async_condition& operator=(async_condition const& other) = delete;

    /** Move construction is disabled; suspended waiters point into the
        internal lists.

        @param other The condition variable that would be moved from.
    */
    async_condition(async_condition&& other) = delete;

    /** Move assignment is disabled; suspended waiters point into the
        internal lists.

        @param other The condition variable that would be moved from.

        @return A reference to `*this`.
    */
    async_condition& operator=(async_condition&& other) = delete;

    /** Destroy the condition variable, canceling every coroutine still waiting.

        Each queued waiter is posted to its executor to resume with
        `error::canceled`, as if its stop token had been triggered. An
        executor that can no longer run it abandons it instead, possibly
        before this destructor returns.

        A waiter a notification already claimed is not queued here and
        is unaffected: it keeps its notification and still resumes
        successfully. Either way no waiter refers to the condition
        variable afterwards.
    */
    ~async_condition()
    {
        while (auto* w = waiters_.pop_front())
        {
            w->list_ = nullptr;
            if (!w->claimed_.exchange(true, std::memory_order_acq_rel))
            {
                w->canceled_ = true;
                w->ex_.post(std::move(w->chain_));
            }
        }
    }

    /** Returns an awaiter that suspends until a notification arrives.

        The wait always suspends: a condition variable remembers
        nothing, so there is no notification waiting to be consumed.
        Test your predicate before awaiting, and re-test after every
        wakeup; see the class documentation.

        @return An awaitable that await-returns `(error_code)`.
    */
    wait_awaiter wait() noexcept { return wait_awaiter{this}; }

    /** Resumes the longest-waiting coroutine, if any.

        Waiters already claimed by a stop callback are skipped, so the
        notification goes to a waiter that can actually act on it. If no
        eligible waiter remains the call does nothing and the
        notification is discarded.

        If the resumed coroutine is destroyed before it runs, which a
        conforming executor does only during shutdown, the notification
        is discarded rather than handed to another waiter. See the
        implementation notes.

        @note If posting a waiter's resumption throws, `std::terminate`
        is called.
    */
    void notify_one() noexcept
    {
        // claim_one does every access to *this: the post below can
        // destroy the waiter on the spot, and with it whatever owns
        // this condition variable.
        if (auto* w = claim_one())
            w->ex_.post(std::move(w->chain_));
    }

    /** Resumes every coroutine waiting at the moment of the call.

        Waiters already claimed by a stop callback are skipped. A
        coroutine that waits again from its own resumption is not woken
        a second time by this call, because the whole queue is claimed
        before anything is posted.

        As with `notify_one()`, a waiter destroyed before it resumes
        drops its wakeup.

        @note If posting a waiter's resumption throws, `std::terminate`
        is called.
    */
    void notify_all() noexcept
    {
        // Claim the whole queue first, then post. The claimed list is a
        // local: a post can destroy a waiter on the spot, and with it
        // whatever owns this condition variable, so nothing below
        // touches *this.
        detail::intrusive_list<wait_awaiter> claimed;
        while (auto* w = waiters_.pop_front())
        {
            w->list_ = nullptr;
            if (!w->claimed_.exchange(true, std::memory_order_acq_rel))
            {
                claimed.push_back(w);
                w->list_ = &claimed;
            }
        }
        while (auto* w = claimed.pop_front())
        {
            w->list_ = nullptr;
            w->ex_.post(std::move(w->chain_));
        }
    }
};

inline async_condition::wait_awaiter* async_condition::claim_one() noexcept
{
    while (auto* w = waiters_.pop_front())
    {
        w->list_ = nullptr;
        if (!w->claimed_.exchange(true, std::memory_order_acq_rel))
            return w;
    }
    return nullptr;
}

}  // namespace capy
}  // namespace boost

#endif
