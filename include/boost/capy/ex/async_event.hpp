//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_ASYNC_EVENT_HPP
#define BOOST_CAPY_ASYNC_EVENT_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/detail/intrusive.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/concept/executor.hpp>
#include <boost/capy/error.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/results.hpp>

#include <stop_token>

#include <atomic>
#include <coroutine>
#include <new>
#include <utility>

/*  async_event implementation notes
    =================================

    Same cancellation pattern as async_mutex (see that file for the
    full discussion on claimed_, stop_cb lifetime, member ordering,
    and threading assumptions).

    Key difference: set() wakes ALL waiters (broadcast), not one.
    It pops every waiter from the list and posts the ones it
    claims. Waiters already claimed by a stop callback are skipped.

    Because set() pops all waiters, a canceled waiter may have been
    removed from the list by set() before its await_resume runs. Each
    waiter therefore records the list it is linked into, if any: the
    event's, or set()'s own while set() posts the waiters it claimed.
    A waiter destroyed or canceled while linked unlinks itself from
    that list, so a post that tears down one claimed waiter, and with
    it another, never leaves set() holding a freed node.

    Only the post is subject to the claim race. A losing stop
    callback does nothing, but set() unlinks every waiter it pops
    whether it claims it or not. That is why await_resume unlinks a
    canceled waiter only when it is still linked.
*/

namespace boost {
namespace capy {

/** Queues coroutines in `wait()` and resumes all of them when `set()` is called.

    This event provides a way to notify multiple coroutines that some
    condition has occurred. When a coroutine awaits an unset event, it
    suspends and is added to a wait queue. When the event is set, all
    waiting coroutines are resumed.

    @par Cancellation

    When a coroutine is suspended waiting for the event and its stop
    token is triggered, the waiter completes with `error::canceled`
    instead of waiting for `set()`.

    If the event is already set, `wait()` completes successfully
    without consulting the stop token. Otherwise a pending stop request
    completes the wait with `error::canceled`. When a stop request races
    with `set()`, whichever reaches the waiter first decides the result.
    If the event is destroyed while waiters are suspended, those waiters
    complete with `error::canceled` instead (or are abandoned if their
    executor can no longer run them).

    @par Zero Allocation

    No heap allocation occurs for wait operations.

    @par Thread Safety

    Distinct objects: Safe.@n
    Shared objects: Unsafe.

    All operations on a shared `async_event` (`wait()`, `set()`,
    `clear()`, `is_set()`, and destruction), as well as destroying a
    suspended waiter, must run on a single-threaded executor or a shared
    @ref strand. Awaiting `wait()` directly on a multi-threaded executor
    without a shared strand is undefined behavior. The waiter's stop
    callback may fire from any thread.

    This type is non-copyable and non-movable because suspended
    waiters hold intrusive pointers into the event's internal list.

    @par Example
    @par !example example

    @see @ref async_mutex, @ref async_waker, @ref strand
*/
class async_event
{
public:
    class wait_awaiter;

private:
    bool set_ = false;
    detail::intrusive_list<wait_awaiter> waiters_;

    // Unlink every waiter and move the ones this call claims into into.
    void claim_all(detail::intrusive_list<wait_awaiter>& into) noexcept;

public:
    /** Suspends the caller until `set()` runs, or resumes it with `error::canceled` on a stop request.
    */
    class wait_awaiter
        : public detail::intrusive_list<wait_awaiter>::node
    {
        friend class async_event;

        async_event* e_;
        coro_chain chain_;
        executor_ref ex_;

        // Declared before stop_cb_buf_: the callback
        // accesses these members, so they must still be
        // alive if the stop_cb_ destructor blocks.
        std::atomic<bool> claimed_{false};
        bool canceled_ = false;
        bool active_ = false;
        detail::intrusive_list<wait_awaiter>* list_ = nullptr;

        struct cancel_fn
        {
            wait_awaiter* self_;

            void operator()() const noexcept
            {
                if(!self_->claimed_.exchange(
                    true, std::memory_order_acq_rel))
                {
                    self_->canceled_ = true;
                    self_->ex_.post(std::move(self_->chain_));
                }
            }
        };

        using stop_cb_t =
            std::stop_callback<cancel_fn>;

        // Aligned storage for stop_cb_t. Declared last:
        // its destructor may block while the callback
        // accesses the members above.
        BOOST_CAPY_MSVC_WARNING_PUSH
        BOOST_CAPY_MSVC_WARNING_DISABLE(4324) // padded due to alignas
        alignas(stop_cb_t)
            unsigned char stop_cb_buf_[sizeof(stop_cb_t)];
        BOOST_CAPY_MSVC_WARNING_POP

        stop_cb_t& stop_cb_() noexcept
        {
            return *std::launder(
                reinterpret_cast<stop_cb_t*>(stop_cb_buf_));
        }

    public:
        /** Destroy the awaiter, leaving the event unable to reach it.

            Destroys the stop callback if one is registered, and unlinks
            the awaiter from the event's wait queue if it is still linked.
            Both are necessary when the coroutine frame is torn down while
            suspended, so that neither `set()` nor the stop callback can
            reach a destroyed awaiter.

            @pre If the awaiter is currently linked in a wait list,
                destruction must run serialized with the event's
                operations (on the same single-threaded executor or
                shared @ref strand).
        */
        ~wait_awaiter()
        {
            if(active_)
                stop_cb_().~stop_cb_t();
            if(list_)
                list_->remove(this);
            std::ignore = chain_.release_handle();
        }

        /** Construct an awaiter for the given event.

            @param e The event to wait on. It must outlive the awaiter.
        */
        explicit wait_awaiter(async_event* e) noexcept
            : e_(e)
        {
        }

        /** Construct by moving.

            The moved-from awaiter is left inert: its destructor no longer
            destroys the stop callback and no longer unlinks from the
            event's wait queue.

            @pre The source has not been suspended (its `await_suspend`
            has not enqueued it).

            @param o The awaiter to move from.
        */
        wait_awaiter(wait_awaiter&& o) noexcept
            : detail::intrusive_list<wait_awaiter>::node()
            , e_(o.e_)
            , chain_(std::move(o.chain_))
            , ex_(o.ex_)
            , claimed_(o.claimed_.load(
                std::memory_order_relaxed))
            , canceled_(o.canceled_)
            , active_(std::exchange(o.active_, false))
            , list_(std::exchange(o.list_, nullptr))
        {
        }

        /** Deleted: a waiter is linked into the event's queue by address.

            @param other The awaiter that would be copied.
        */
        wait_awaiter(wait_awaiter const& other) = delete;

        /** Deleted: a waiter is linked into the event's queue by address.

            @param other The awaiter that would be assigned from.

            @return A reference to `*this`.
        */
        wait_awaiter& operator=(wait_awaiter const& other) = delete;

        /** Deleted: a waiter is linked into the event's queue by address.

            @param other The awaiter that would be moved from.

            @return A reference to `*this`.
        */
        wait_awaiter& operator=(wait_awaiter&& other) = delete;

        /** Check whether the event is already set.

            If the event is set, the awaiting coroutine does not suspend.

            @return `true` if the event is set; otherwise `false`.
        */
        bool await_ready() const noexcept
        {
            return e_->set_;
        }

        /** Enqueue the awaiting coroutine until the event is set.

            This is the @ref ContextAwaitable overload of `await_suspend`.

            If a stop request is already pending on `env->stop_token`, the
            awaiter records the cancellation and does not enqueue.

            Otherwise it stores `h` and `env->executor`, links itself into
            the event's wait queue, and registers a stop callback on
            `env->stop_token`. Exactly one of `set()`, that callback, and
            the event's destructor posts `h` through the stored executor.
            Whichever claims the waiter first does so.

            @param h The awaiting coroutine, resumed when the event is set
            or the wait is canceled.

            @param env The execution environment. Its executor posts the
            resumption and its stop token is watched for the duration of
            the wait. It must outlive the wait.

            A returned `h` resumes the awaiting coroutine at once without
            enqueuing it. A returned `std::noop_coroutine()` leaves the
            coroutine suspended and returns control to the resumer.

            @return `h` if stop was already requested; otherwise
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
            e_->waiters_.push_back(this);
            list_ = &e_->waiters_;
            ::new(stop_cb_buf_) stop_cb_t(
                env->stop_token, cancel_fn{this});
            active_ = true;
            return std::noop_coroutine();
        }

        /** Complete the wait and report the outcome.

            Destroys the stop callback if one is registered, and leaves
            the awaiter unlinked from the event's wait queue.

            @return `results<>` - empty if the event was set, or
                `error::canceled` if canceled or the event was destroyed.
        */
        [[nodiscard]] results<> await_resume() noexcept
        {
            if(active_)
            {
                stop_cb_().~stop_cb_t();
                active_ = false;
            }
            if(canceled_)
            {
                if(list_)
                {
                    list_->remove(this);
                    list_ = nullptr;
                }
                return {make_error_code(
                    error::canceled)};
            }
            return {{}};
        }
    };

    /// Construct an unset event.
    async_event() = default;

    /** Deleted: suspended waiters point into the event's wait queue.

        @param other The event that would be copied.
    */
    async_event(async_event const& other) = delete;

    /** Deleted: suspended waiters point into the event's wait queue.

        @param other The event that would be assigned from.

        @return A reference to `*this`.
    */
    async_event& operator=(async_event const& other) = delete;

    /** Deleted: suspended waiters point into the event's wait queue.

        @param other The event that would be moved from.
    */
    async_event(async_event&& other) = delete;

    /** Deleted: suspended waiters point into the event's wait queue.

        @param other The event that would be moved from.

        @return A reference to `*this`.
    */
    async_event& operator=(async_event&& other) = delete;

    /** Destroy the event, canceling every coroutine still waiting.

        Each waiter is posted to its executor to resume with
        `error::canceled`, as if its stop token had been triggered. An
        executor that can no longer run it abandons it instead, possibly
        before this destructor returns. Either way the waiter no longer
        refers to the event.

        @note If posting a waiter's resumption throws, `std::terminate`
        is called.
    */
    ~async_event()
    {
        while(auto* w = waiters_.pop_front())
        {
            w->list_ = nullptr;
            if(!w->claimed_.exchange(true, std::memory_order_acq_rel))
            {
                w->canceled_ = true;
                w->ex_.post(std::move(w->chain_));
            }
        }
    }

    /** Return an awaiter that waits until the event is set.

        If the event is already set, completes immediately without
        consulting the stop token.

        @return An awaitable yielding `results<>` (`std::tuple<std::error_code>`),
            empty when the event is set or `error::canceled` if canceled
            or the event is destroyed.
    */
    wait_awaiter wait() noexcept
    {
        return wait_awaiter{this};
    }

    /** Post every waiting coroutine to its executor and mark the event set.

        Each waiting coroutine is posted to its executor. Canceled waiters
        are skipped. Subsequent calls to wait() complete
        immediately until clear() is called.

        @note If posting a waiter's resumption throws, `std::terminate`
        is called.
    */
    void set() noexcept
    {
        set_ = true;
        // A post can destroy a waiter on the spot, and with it whatever
        // owns this event; nothing below touches *this.
        detail::intrusive_list<wait_awaiter> claimed;
        claim_all(claimed);
        while(auto* w = claimed.pop_front())
        {
            w->list_ = nullptr;
            w->ex_.post(std::move(w->chain_));
        }
    }

    /** Clear the event.

        Subsequent calls to wait() suspend until
        set() is called again.
    */
    void clear() noexcept
    {
        set_ = false;
    }

    /** Check whether the event is currently set.

        @return `true` if the event is set; otherwise `false`.
    */
    bool is_set() const noexcept
    {
        return set_;
    }
};

inline void
async_event::claim_all(
    detail::intrusive_list<wait_awaiter>& into) noexcept
{
    while(auto* w = waiters_.pop_front())
    {
        w->list_ = nullptr;
        if(!w->claimed_.exchange(true, std::memory_order_acq_rel))
        {
            into.push_back(w);
            w->list_ = &into;
        }
    }
}

} // namespace capy
} // namespace boost

#endif
