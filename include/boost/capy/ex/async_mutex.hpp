//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_ASYNC_MUTEX_HPP
#define BOOST_CAPY_ASYNC_MUTEX_HPP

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

/*  async_mutex implementation notes
    ================================

    Waiters form a doubly-linked intrusive list (fair FIFO). lock_awaiter
    inherits intrusive_list<lock_awaiter>::node; the list is owned by
    async_mutex::waiters_.

    Cancellation via stop_token
    ---------------------------
    A std::stop_callback is registered in await_suspend. Two actors can
    race to resume the suspended coroutine: unlock() and the stop callback.
    An atomic bool `claimed_` resolves the race -- whoever does
    claimed_.exchange(true) and reads false wins. The loser does nothing.

    The stop callback calls ex_.post(cont_). The stop_callback is
    destroyed later in await_resume. cancel_fn touches no members
    after post returns (same pattern as delete-this).

    unlock() pops waiters from the front. If the popped waiter was
    already claimed by the stop callback, unlock() skips it and tries
    the next. await_resume removes the (still-linked) canceled waiter
    via waiters_.remove(this).

    The stop_callback lives in the aligned byte buffer stop_cb_buf_ to
    suppress automatic construction/destruction. Placement new in
    await_suspend, explicit destructor call in await_resume and
    ~lock_awaiter.

    Member ordering constraint
    --------------------------
    stop_cb_buf_ must be declared AFTER the members the callback
    accesses (cont_, ex_, claimed_, canceled_). If the stop_cb_
    destructor blocks waiting for a concurrent callback, those members
    must still be alive (C++ destroys in reverse declaration order).

    active_, in_list_ and granted_ flags
    ------------------------------------
    active_ tracks stop_cb_ lifetime. in_list_ tracks list membership;
    whoever pops the node (unlock() or ~async_mutex) clears it, so it
    can be false while active_ is still true. granted_ marks a waiter
    handed the lock but not yet resumed. The destructor uses all three
    to clean up if the coroutine is destroyed while suspended (e.g.
    execution_context shutdown).

    Cancellation scope
    ------------------
    If the mutex is unlocked, await_ready acquires it immediately
    without checking the stop token. This is intentional: the fast path
    has no token access and no overhead. Otherwise await_suspend
    cancels on a stop request already pending, without enqueuing, and
    the stop callback cancels a later one.

    Threading assumptions
    ---------------------
    - All list mutations happen on the executor thread (await_suspend,
      await_resume, unlock, ~lock_awaiter).
    - The stop callback may fire from any thread, but only touches
      claimed_ (atomic) and then calls post. It never touches the
      list.
    - ~lock_awaiter must be called from the executor thread. This is
      guaranteed during normal shutdown but NOT if the coroutine frame
      is destroyed from another thread while a stop callback could
      fire (precondition violation, same as cppcoro/folly).
*/

namespace boost {
namespace capy {

/** Queues coroutines in `lock()` and resumes exactly one when the mutex is free.

    This mutex provides mutual exclusion for coroutines without blocking.
    When a coroutine attempts to acquire a locked mutex, it suspends and
    is added to an intrusive wait queue. When the holder unlocks, the next
    waiter is resumed with the lock held.

    @par Cancellation

    When a coroutine is suspended waiting for the mutex and its stop
    token is triggered, the waiter completes with `error::canceled`
    instead of acquiring the lock.

    If the mutex is unlocked, `lock()` acquires it without consulting
    the stop token. Otherwise a pending stop request completes the wait
    with `error::canceled`. When a stop request races with `unlock()`,
    whichever reaches the waiter first decides the result. If the mutex
    is destroyed while waiters are suspended or before a granted waiter
    resumes, those waiters complete with `error::canceled` instead (or
    are abandoned if their executor can no longer run them).

    @par Zero Allocation

    No heap allocation occurs for lock operations.

    @par Thread Safety

    Distinct objects: Safe.@n
    Shared objects: Unsafe.

    All operations on a shared `async_mutex` (`lock()`, `scoped_lock()`,
    `unlock()`, `is_locked()`, and destruction), as well as destroying
    a suspended waiter, must run on a single-threaded executor or a
    shared @ref strand. Awaiting `lock()` or `scoped_lock()` directly
    on a multi-threaded executor without a shared strand is undefined
    behavior. The waiter's stop callback may fire from any thread.

    This type is non-copyable and non-movable because suspended
    waiters hold intrusive pointers into the mutex's internal list.

    @par Example
    @par !example example

    @see @ref async_event, @ref async_waker, @ref strand
*/
class async_mutex
{
public:
    class lock_awaiter;
    class lock_guard;
    class lock_guard_awaiter;

private:
    bool locked_ = false;
    detail::intrusive_list<lock_awaiter> waiters_;
    // Handed the lock but not yet resumed; the destructor must reach it.
    lock_awaiter* granted_to_ = nullptr;

    // State of the unlock() in progress, on its own stack: a post can
    // destroy the granted waiter, re-entering unlock(), or this mutex.
    struct unlock_scope
    {
        bool again = false;
        bool gone = false;
    };
    unlock_scope* unlocking_ = nullptr;

public:
    /** Suspends the caller until the mutex is free, or resumes it with `error::canceled` on a stop request.
    */
    class lock_awaiter
        : public detail::intrusive_list<lock_awaiter>::node
    {
        friend class async_mutex;

        async_mutex* m_;
        coro_chain chain_;
        executor_ref ex_;

        // These members must be declared before stop_cb_buf_
        // (see the comment on it below).
        std::atomic<bool> claimed_{false};
        bool canceled_ = false;
        bool active_ = false;

        // Set by unlock() when it hands the lock to this waiter.
        bool granted_ = false;

        // Cleared by whoever pops the node, so a waiter outliving
        // its mutex never reaches through m_.
        bool in_list_ = false;

        struct cancel_fn
        {
            lock_awaiter* self_;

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
        /** Destroy the awaiter, unlinking from the wait list or handing off the lock.

            If destroyed while suspended on the mutex wait list (during
            coroutine chain unwinding), unlinks from `waiters_` and
            disarms `chain_`; if the lock was already granted before the
            awaiter resumed, passes the lock to the next waiter.

            @pre If the awaiter is currently queued or granted, destruction
                must run serialized with the mutex's operations (on the
                same single-threaded executor or shared @ref strand).
        */
        ~lock_awaiter()
        {
            if(active_)
            {
                stop_cb_().~stop_cb_t();
            }
            if(in_list_)
                m_->waiters_.remove(this);
            // If this awaiter is being destroyed while still suspended,
            // the enclosing coroutine chain is already unwinding from its
            // root; disarm chain_ so ~coro_chain() does not re-enter abandon().
            std::ignore = chain_.release_handle();
            // Handed the lock but destroyed before resuming: pass it on.
            if(granted_)
            {
                m_->granted_to_ = nullptr;
                m_->unlock();
            }
        }

        /** Construct an awaiter for the given mutex.

            @param m The mutex to acquire. It must outlive the awaiter,
            unless the mutex's destructor runs while the awaiter is
            suspended. The destructor then cancels the awaiter.
        */
        explicit lock_awaiter(async_mutex* m) noexcept
            : m_(m)
        {
        }

        /** Construct by moving.

            The moved-from awaiter is left inert: its destructor no longer
            destroys the stop callback and no longer unlinks from the
            mutex's wait queue.

            @pre The source has not been suspended (its `await_suspend`
            has not enqueued it).

            @param o The awaiter to move from.
        */
        lock_awaiter(lock_awaiter&& o) noexcept
            : detail::intrusive_list<lock_awaiter>::node()
            , m_(o.m_)
            , chain_(std::move(o.chain_))
            , ex_(o.ex_)
            , claimed_(o.claimed_.load(
                std::memory_order_relaxed))
            , canceled_(o.canceled_)
            , active_(std::exchange(o.active_, false))
            , granted_(std::exchange(o.granted_, false))
            , in_list_(std::exchange(o.in_list_, false))
        {
        }

        /** Deleted: a waiter is linked into the mutex's queue by address.

            @param other The awaiter that would be copied.
        */
        lock_awaiter(lock_awaiter const& other) = delete;

        /** Deleted: a waiter is linked into the mutex's queue by address.

            @param other The awaiter that would be assigned from.

            @return A reference to `*this`.
        */
        lock_awaiter& operator=(lock_awaiter const& other) = delete;

        /** Deleted: a waiter is linked into the mutex's queue by address.

            @param other The awaiter that would be moved from.

            @return A reference to `*this`.
        */
        lock_awaiter& operator=(lock_awaiter&& other) = delete;

        /** Acquire the mutex if it is free, reporting whether to suspend.

            This is not a pure query: on the fast path it takes the lock.
            When the mutex is unlocked, it marks the mutex locked and
            reports that no suspension is needed. The stop token is not
            consulted, so an uncontended `lock()` succeeds even when stop
            has already been requested. On `false` the coroutine suspends.

            @return `true` if the mutex was free and is now held; else `false`.
        */
        bool await_ready() const noexcept
        {
            if(!m_->locked_)
            {
                m_->locked_ = true;
                return true;
            }
            return false;
        }

        /** Enqueue the awaiting coroutine until the mutex is released.

            This is the @ref ContextAwaitable overload of `await_suspend`.

            If a stop request is already pending on `env->stop_token`, the
            awaiter records the cancellation and does not enqueue. The
            mutex is not acquired.

            Otherwise it stores `h` and `env->executor`, links itself into
            the back of the mutex's wait queue, and registers a stop
            callback on `env->stop_token`. Whichever of `unlock()`, that
            callback, and the mutex's destructor claims the awaiter first
            posts `h` through the stored executor. The others skip it.

            @param h The awaiting coroutine, resumed when the mutex is
            acquired or the wait is canceled.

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
            m_->waiters_.push_back(this);
            in_list_ = true;
            ::new(stop_cb_buf_) stop_cb_t(
                env->stop_token, cancel_fn{this});
            active_ = true;
            return std::noop_coroutine();
        }

        /** Complete the acquisition and report the outcome.

            Destroys the stop callback if one is registered, and unlinks a
            canceled awaiter from the wait queue. An `error::canceled`
            result means the stop token won the race or the mutex was
            destroyed. The mutex is then not held.

            @return `results<>` - empty if the lock is now held, or
                `error::canceled` if canceled or the mutex was destroyed.
        */
        [[nodiscard]] results<> await_resume() noexcept
        {
            if(std::exchange(granted_, false))
                m_->granted_to_ = nullptr;
            if(active_)
            {
                stop_cb_().~stop_cb_t();
                if(canceled_)
                {
                    if(in_list_)
                    {
                        m_->waiters_.remove(this);
                        in_list_ = false;
                    }
                    active_ = false;
                    return {make_error_code(
                        error::canceled)};
                }
                active_ = false;
            }
            if(canceled_)
                return {make_error_code(
                    error::canceled)};
            return {{}};
        }
    };

    /** Unlocks the mutex automatically when destroyed.
    */
    class [[nodiscard]] lock_guard
    {
        async_mutex* m_;

    public:
        /** Destroy the guard, unlocking the mutex if it holds one.

            @pre If `*this` holds a mutex, that mutex must still be alive
                and locked, and destruction must run serialized with the
                mutex's operations (on the same single-threaded executor or
                shared @ref strand).
        */
        ~lock_guard()
        {
            if(m_)
                m_->unlock();
        }

        /// Construct a guard that holds no mutex.
        lock_guard() noexcept
            : m_(nullptr)
        {
        }

        /** Construct a guard that releases the given mutex on destruction.

            Adopts an already-held lock; it does not acquire one.

            @param m The mutex to unlock on destruction. It must outlive
            the guard.
        */
        explicit lock_guard(async_mutex* m) noexcept
            : m_(m)
        {
        }

        /** Construct by moving, transferring the lock.

            @par Postconditions
            `o` holds no mutex, and its destructor unlocks nothing.

            @param o The guard to move from.
        */
        lock_guard(lock_guard&& o) noexcept
            : m_(std::exchange(o.m_, nullptr))
        {
        }

        /** Assign by moving, transferring the lock.

            If this guard already holds a mutex, that mutex is unlocked
            first. Self-assignment is a no-op.

            @par Postconditions
            `o` holds no mutex, and its destructor unlocks nothing.

            @param o The guard to move from.

            @return A reference to `*this`.
        */
        lock_guard& operator=(lock_guard&& o) noexcept
        {
            if(this != &o)
            {
                if(m_)
                    m_->unlock();
                m_ = std::exchange(o.m_, nullptr);
            }
            return *this;
        }

        /** Deleted: a guard uniquely owns the lock.

            @param other The guard that would be copied.
        */
        lock_guard(lock_guard const& other) = delete;

        /** Deleted: a guard uniquely owns the lock.

            @param other The guard that would be assigned from.

            @return A reference to `*this`.
        */
        lock_guard& operator=(lock_guard const& other) = delete;
    };

    /** Acquires the mutex like `lock_awaiter`, then resumes with a `lock_guard` that unlocks it.
    */
    class lock_guard_awaiter
    {
        async_mutex* m_;
        lock_awaiter inner_;

    public:
        /** Construct an awaiter for the given mutex.

            @param m The mutex to acquire. It must outlive the awaiter,
            unless the mutex's destructor runs while the awaiter is
            suspended. The destructor then cancels the awaiter.
        */
        explicit lock_guard_awaiter(async_mutex* m) noexcept
            : m_(m)
            , inner_(m)
        {
        }

        /** Acquire the mutex if it is free, reporting whether to suspend.

            Delegates to @ref lock_awaiter::await_ready, so as there this is
            not a pure query: on the fast path it takes the lock. On
            `false` the coroutine suspends.

            @return `true` if the mutex was free and is now held; else `false`.
        */
        bool await_ready() const noexcept
        {
            return inner_.await_ready();
        }

        /** Enqueue the awaiting coroutine until the mutex is released.

            This is the @ref ContextAwaitable overload of `await_suspend`. It
            delegates to @ref lock_awaiter::await_suspend on the wrapped
            awaiter, so it has that function's contract.

            @param h The awaiting coroutine, resumed when the mutex is
            acquired or the wait is canceled.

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
            return inner_.await_suspend(h, env);
        }

        /** Complete the acquisition and report the outcome.

            The result destructures as `[ec, guard]`. On success `ec` is
            empty and `guard` holds the mutex, releasing it when destroyed.
            If the wait was canceled or the mutex was destroyed, `ec` is
            `error::canceled` and `guard` holds no mutex.

            @return A `results<lock_guard>` holding the outcome and guard.
        */
        [[nodiscard]] results<lock_guard> await_resume() noexcept
        {
            auto r = inner_.await_resume();
            if(std::get<0>(r))
                return {std::get<0>(r), lock_guard()};
            return {std::error_code(), lock_guard(m_)};
        }
    };

    /// Construct an unlocked mutex.
    async_mutex() = default;

    /** Destroy the mutex, canceling every coroutine still waiting.

        Each waiter is posted to its executor to resume with
        `error::canceled`, as if its stop token had been triggered. An
        executor that can no longer run it abandons it instead, possibly
        before this destructor returns. Either way the waiter no longer
        refers to the mutex.

        A waiter handed the lock but not yet resumed resumes with
        `error::canceled` instead, holding nothing.

        @pre No coroutine holds the lock, other than a waiter handed it
        by `unlock()` but not yet resumed.

        @note If posting a waiter's resumption throws, `std::terminate`
        is called.
    */
    ~async_mutex()
    {
        if(unlocking_)
            unlocking_->gone = true;
        // Already posted, so it is only told the lock no longer exists.
        if(granted_to_)
        {
            granted_to_->granted_ = false;
            granted_to_->canceled_ = true;
        }
        while(auto* w = waiters_.pop_front())
        {
            w->in_list_ = false;
            if(!w->claimed_.exchange(true, std::memory_order_acq_rel))
            {
                w->canceled_ = true;
                w->ex_.post(std::move(w->chain_));
            }
        }
    }

    /** Deleted: suspended waiters point into the mutex's wait queue.

        @param other The mutex that would be copied.
    */
    async_mutex(async_mutex const& other) = delete;

    /** Deleted: suspended waiters point into the mutex's wait queue.

        @param other The mutex that would be assigned from.

        @return A reference to `*this`.
    */
    async_mutex& operator=(async_mutex const& other) = delete;

    /** Deleted: suspended waiters point into the mutex's wait queue.

        @param other The mutex that would be moved from.
    */
    async_mutex(async_mutex&& other) = delete;

    /** Deleted: suspended waiters point into the mutex's wait queue.

        @param other The mutex that would be moved from.

        @return A reference to `*this`.
    */
    async_mutex& operator=(async_mutex&& other) = delete;

    /** Return an awaiter that acquires the mutex.

        @return An awaitable yielding `results<>` (`std::tuple<std::error_code>`),
            empty on acquisition or `error::canceled` if canceled or the
            mutex is destroyed.
    */
    lock_awaiter lock() noexcept
    {
        return lock_awaiter{this};
    }

    /** Return an awaiter that acquires the mutex with RAII.

        @return An awaitable yielding `results<lock_guard>`
            (`std::tuple<std::error_code, lock_guard>`), empty with an
            active guard on acquisition, or `error::canceled` with an
            empty guard if canceled or the mutex is destroyed.
    */
    lock_guard_awaiter scoped_lock() noexcept
    {
        return lock_guard_awaiter(this);
    }

    /** Release the mutex.

        If waiters are queued, the next eligible waiter is posted to its
        executor to resume with the lock held. Canceled waiters are
        skipped. If no eligible waiter remains, the mutex becomes
        unlocked.

        @pre The calling coroutine holds the lock.

        @note If posting a waiter's resumption throws, `std::terminate`
        is called.
    */
    void unlock() noexcept
    {
        if(unlocking_)
        {
            // Reached from a granted waiter destroyed by the post below;
            // that call hands the lock on once the post returns.
            unlocking_->again = true;
            return;
        }
        unlock_scope scope;
        unlocking_ = &scope;
        do
        {
            scope.again = false;
            auto* waiter = grant_next();
            if(!waiter)
                break;
            waiter->ex_.post(std::move(waiter->chain_));
            if(scope.gone)
                return;
        }
        while(scope.again);
        unlocking_ = nullptr;
    }

private:
    // Hand the lock to the next unclaimed waiter, or release it.
    lock_awaiter* grant_next() noexcept
    {
        while(auto* waiter = waiters_.pop_front())
        {
            waiter->in_list_ = false;
            if(!waiter->claimed_.exchange(
                true, std::memory_order_acq_rel))
            {
                waiter->granted_ = true;
                granted_to_ = waiter;
                return waiter;
            }
        }
        locked_ = false;
        return nullptr;
    }

public:
    /** Check whether the mutex is currently locked.

        @return `true` if the mutex is held; otherwise `false`.
    */
    bool is_locked() const noexcept
    {
        return locked_;
    }
};

} // namespace capy
} // namespace boost

#endif
