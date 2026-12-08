//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_EX_THREAD_POOL_HPP
#define BOOST_CAPY_EX_THREAD_POOL_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/work.hpp>
#if BOOST_CAPY_HAS_COROUTINES
# include <boost/capy/ex/coro_chain.hpp>
# include <coroutine>
#endif
#include <cstddef>
#include <string_view>

namespace boost {
namespace capy {

/** Distributes posted work across a fixed group of worker threads via a shared queue.

    Use this when you need to run coroutines on multiple threads
    without the overhead of creating and destroying threads for
    each task. Work items are distributed across the pool using
    a shared queue.

    @par Thread Safety
    Distinct objects: Safe.
    Shared objects: Safe for @ref get_executor, @ref join, and
    @ref stop. Unsafe for construction and destruction.

    @note `join()` waits only for work that holds outstanding-work
    counting, which `run_async` (and `make_work_guard`) provide. A bare
    `executor_type::post()` does not register outstanding work, so
    `join()` does not wait for it.

    @note A pool allocates coroutine frames with `std::allocator<void>`,
    not the recycling resource that is the @ref execution_context
    default. Call @ref execution_context::set_frame_allocator to change
    it.

    @par Example
    @par !example example

*/
class BOOST_CAPY_DECL
    thread_pool
    : public execution_context
{
    class impl;
    impl* impl_;

public:
    class executor_type;

    /** Destroy the thread pool.

        Stops the pool, joins its worker threads, then abandons any
        work that has not started:

        @li Calls @ref stop. Each worker thread finishes the item it
            is running and exits; queued work is not run.
        @li Joins the worker threads. Unlike @ref join, this does not
            wait for outstanding work. If @ref join was already called,
            the threads are already joined and this step does nothing.
        @li Shuts down the pool's services, abandons every coroutine
            still queued on the pool or its strands, then destroys the
            services.
            Each abandoned chain is unwound, without delivering a
            result, on the executor of the coroutine that started it.
            That happens during this destructor when the executor is
            this pool, and later when it belongs to another execution
            context.
            See @ref coro_chain.

        To let queued work finish first, call @ref join before the
        pool is destroyed.

        @pre No thread outside this pool may post or dispatch work to it
        (or to a strand built on it) concurrently with, or after,
        destruction. Doing so is undefined behavior. Submit such work
        through @ref run_async and call @ref join, without calling
        @ref stop, before the pool is destroyed, so it has completed
        first. A thread owned by one of this pool's services may post
        or dispatch until that service's `shutdown()` returns.

        @pre Must not be called from a thread in this pool. A worker
        thread cannot join itself, so this calls `std::terminate`.
    */
    ~thread_pool();

    /** Construct a thread pool.

        Records the requested worker count; no threads are created
        yet. Threads start lazily on the executor's first `post()`.
        If `num_threads` is zero, the number of threads is set to
        the hardware concurrency, or one if that cannot be determined.

        Sets the pool's frame allocator to `std::allocator<void>`,
        replacing the @ref execution_context default. Call
        @ref execution_context::set_frame_allocator to change it.

        @par Exception Safety
        Strong guarantee. If an exception is thrown, everything the
        constructor allocated has been released.

        @throws std::bad_alloc If memory allocation fails.

        @param num_threads The number of worker threads, or zero
            for automatic selection.

        @param thread_name_prefix The prefix for worker thread names.
            Thread names appear as "{prefix}0", "{prefix}1", etc.
            The prefix is truncated to 12 characters. Defaults to
            "capy-pool-".
    */
    explicit
    thread_pool(
        std::size_t num_threads = 0,
        std::string_view thread_name_prefix = "capy-pool-");

    /** Copy construction is disabled; a pool owns its worker threads.

        @param other The pool that would be copied.
    */
    thread_pool(thread_pool const& other) = delete;

    /** Copy assignment is disabled; a pool owns its worker threads.

        @param other The pool that would be assigned from.

        @return A reference to `*this`.
    */
    thread_pool& operator=(thread_pool const& other) = delete;

    /** Wait for all outstanding work to complete.

        Blocks the calling thread until all outstanding work
        tracked by
        @ref executor_type::on_work_started and
        @ref executor_type::on_work_finished completes. After all
        work finishes, joins the worker threads.

        If @ref stop is called while `join()` is blocking, the
        pool stops without waiting for remaining work to
        complete. Worker threads finish their current item and
        exit; `join()` still waits for all threads to be joined
        before returning.

        Only the first call performs the join. A later call returns
        immediately, even while the first call is still blocking on
        another thread.

        @pre Must not be called from a thread in this pool (undefined
        behavior).

        @par Postconditions
        If this call performed the join, all worker threads have
        been joined. The pool cannot be reused.

        @par Thread Safety
        May be called from any thread not in this pool.
    */
    void
    join() noexcept;

    /** Request all worker threads to stop.

        Signals all threads to exit after finishing their current
        work item. Queued work that has not started stays queued
        until the pool is destroyed, which abandons it. Does not
        wait for threads to exit.

        If @ref join is blocking on another thread, calling
        `stop()` causes it to stop waiting for outstanding
        work. The `join()` call still waits for worker threads
        to finish their current item and exit before returning.

        @par Thread Safety
        May be called concurrently from any thread, including a
        thread in this pool.
    */
    void
    stop() noexcept;

    /** Return an executor for this thread pool.

        @return An executor associated with this thread pool.
    */
    executor_type
    get_executor() const noexcept;
};

/** Runs continuations on the worker threads of a thread_pool.

    Executors are lightweight handles that can be copied and stored.
    All copies refer to the same underlying thread pool.

    @par Thread Safety
    Distinct objects: Safe.
    Shared objects: Safe.

    @par Example
    @par !example example
*/
class thread_pool::executor_type
{
    friend class thread_pool;

    thread_pool* pool_ = nullptr;

    explicit
    executor_type(thread_pool& pool) noexcept
        : pool_(&pool)
    {
    }

    BOOST_CAPY_DECL
    bool
    running_in_this_thread() const noexcept;

public:
    /** Construct a default null executor.

        The resulting executor is not associated with any pool.
        `context()`, `dispatch()`, and `post()` require the
        executor to be associated with a pool before use.
    */
    executor_type() = default;

    /** Return the underlying thread pool.

        @return A reference to the associated pool. The behavior is
            undefined if the executor is not associated with a pool.
    */
    thread_pool&
    context() const noexcept
    {
        return *pool_;
    }

    /** Notify that work has started.

        Increments the outstanding work count. Must be paired
        with a subsequent call to @ref on_work_finished.

        @see @ref on_work_finished, @ref work_guard
    */
    BOOST_CAPY_DECL
    void
    on_work_started() const noexcept;

    /** Notify that work has finished.

        Decrements the outstanding work count. When the count
        reaches zero after @ref thread_pool::join is called,
        the pool's worker threads are signaled to stop.

        @pre A preceding call to @ref on_work_started was made.

        @see @ref on_work_started, @ref work_guard
    */
    BOOST_CAPY_DECL
    void
    on_work_finished() const noexcept;

#if BOOST_CAPY_HAS_COROUTINES
    /** Dispatch a coroutine chain for execution.

        If the calling thread is a worker of this pool, consumes `c`
        via `c.release_handle()` for symmetric transfer so the caller
        can resume the leaf coroutine inline. Otherwise, posts `c` as
        @ref post does and returns `std::noop_coroutine()`. On that
        path, the chain is not run if the pool stops first,
        and a call that races with @ref thread_pool::stop can go
        either way. See @ref post.

        @param c The coroutine chain to execute; ownership is transferred on success.

        @return The leaf handle when the calling thread is a pool worker;
                `std::noop_coroutine()` otherwise.

        @throws std::system_error If this call posts and must start
            the pool's worker threads, and a thread cannot be started.
            `c` is not queued and remains held by the caller.
            Threads that did start keep running, and a later call
            starts only the missing ones.
    */
    std::coroutine_handle<>
    dispatch(coro_chain&& c) const
    {
        if(running_in_this_thread())
            return c.release_handle();
        post(std::move(c));
        return std::noop_coroutine();
    }
#endif

    /** Post a work item to the thread pool.

        The work item is resumed on one of the pool's worker threads,
        unless the pool stops first. The pool stops when
        @ref thread_pool::stop is called, or when
        @ref thread_pool::join has finished waiting for outstanding
        work. A work item still queued when the pool stops, or
        posted after it stops, is not run. It stays queued until
        the pool is destroyed, which resets it via @ref work_item::reset
        (unwinding any queued coroutine chain).

        A call that races with @ref thread_pool::stop on another
        thread can therefore go either way, and nothing in the call
        tells the caller which.

        @param w The work item to execute; ownership is transferred on success.

        @throws std::system_error If this call must start the pool's
            worker threads, and a thread cannot be started. `w` is not
            queued and remains held by the caller.
            Threads that did start keep running, and a later call
            starts only the missing ones.
    */
    BOOST_CAPY_DECL
    void
    post(work_item&& w) const;

    /** Return true if two executors refer to the same thread pool.

        @param other The executor to compare against.

        @return `true` if both executors refer to the same pool.
    */
    bool
    operator==(executor_type const& other) const noexcept
    {
        return pool_ == other.pool_;
    }
};

} // capy
} // boost

#endif
