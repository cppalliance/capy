//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_EX_RUN_SYNC_HPP
#define BOOST_CAPY_EX_RUN_SYNC_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/work.hpp>

#include <thread>
#include <utility>

#if BOOST_CAPY_HAS_COROUTINES
# include <boost/capy/concept/context_awaitable.hpp>
# include <boost/capy/concept/context_runnable.hpp>
# include <boost/capy/detail/run.hpp>
# include <boost/capy/ex/await_context.hpp>
# include <boost/capy/ex/coro_chain.hpp>
# include <boost/capy/ex/frame_allocator.hpp>
# include <boost/capy/ex/frame_cb.hpp>
# include <boost/capy/results.hpp>
# include <atomic>
# include <coroutine>
# include <exception>
# include <memory_resource>
# include <stop_token>
# include <type_traits>
#endif

/*
    Synchronous task execution (`run_sync`, `sync_context`, `sync_executor`).

    `run_sync` drives a `ContextRunnable` coroutine inline on the calling
    thread without an event loop, mutex, or heap-allocated root state.
    Like `run_async`, it uses a two-call `run_sync(...)(task)` shape:
    the wrapper constructor saves the current thread-local frame allocator
    and installs the new one before C++ evaluates the task argument's
    `operator new`, and the wrapper destructor restores `saved_tls_` in
    LIFO order at the end of the full-expression.

    Three invariants hold across every launch:
    1. Same-thread inline completion and single-use launchers:
       `sync_executor` records the thread ID that created it. `dispatch`
       releases a non-empty chain only on that thread (delegating to
       `post` off-thread), `detail::sync_op::do_resume` terminates if
       invoked off the launch thread, and `run_sync_wrapper` terminates
       if invoked more than once or from another thread.
    2. Executor shutdown contract: once `sync_context::shutdown()` begins,
       both `dispatch` and `post` discard submitted work via `reset()`
       without throwing.
    3. Loud rejection of asynchronous suspension: while open,
       `sync_executor::post` throws `std::system_error` with
       `error::async_not_supported`, and any awaitable returning to
       `run_sync` while still suspended triggers `std::terminate`.
*/

namespace boost {
namespace capy {

class sync_context;

/** Dispatches inline on its bound thread and rejects deferred `post` calls.

    Provides the @ref Executor handle used by @ref run_sync. Each executor
    captures `std::this_thread::get_id()` on construction:

    @li Once `context().is_shutdown()` is `true`, both @ref dispatch and
        @ref post discard submitted work via `reset()` without throwing.
    @li On an open context, @ref dispatch returns `std::noop_coroutine()`
        for an empty chain without throwing, releases a non-empty chain
        for immediate symmetric transfer when called on the bound thread,
        and delegates non-empty off-thread calls to @ref post before
        releasing the handle.
    @li While the context is open, @ref post leaves its argument untouched
        and throws `std::system_error` carrying @ref error::async_not_supported.

    @par Thread Safety
    Distinct objects: Safe.
    Shared objects: Safe.

    @see @ref sync_context, @ref get_sync_context, @ref run_sync
*/
struct BOOST_CAPY_SYMBOL_VISIBLE sync_executor
{
    /** Construct a default null executor.

        `context()`, `dispatch()`, and `post()` require the executor to be
        bound to a @ref sync_context before use.
    */
    sync_executor() = default;

    /** Construct an executor bound to `ctx` and the calling thread.

        @param ctx The owning synchronous execution context.
    */
    explicit sync_executor(sync_context& ctx) noexcept
        : ctx_(&ctx)
        , tid_(std::this_thread::get_id())
    {
    }

    /** Return whether the calling thread matches this executor's bound thread.

        @return `true` when bound to a context and called on the thread
            that constructed this executor.
    */
    bool
    running_in_this_thread() const noexcept
    {
        return ctx_ != nullptr &&
            std::this_thread::get_id() == tid_;
    }

    /** Return the associated synchronous execution context.

        @pre This executor is bound to a valid @ref sync_context.

        @return A reference to the associated @ref sync_context.
    */
    sync_context&
    context() const noexcept
    {
        return *ctx_;
    }

    /// No-op work tracking hook satisfying @ref Executor.
    void on_work_started() const noexcept
    {
    }

    /// No-op work tracking hook satisfying @ref Executor.
    void on_work_finished() const noexcept
    {
    }

#if BOOST_CAPY_HAS_COROUTINES
    /** Release `c` for inline symmetric transfer on the bound thread.

        If the owning context has entered shutdown, resets `c` and returns
        `std::noop_coroutine()`. On an open context, an empty `c` returns
        `std::noop_coroutine()` immediately without checking the thread or
        throwing. For a non-empty `c`, returns `c.release_handle()` on the
        bound thread, or delegates to @ref post on any other thread without
        releasing `c`.

        @param c The coroutine chain to execute inline on the bound thread.

        @return `c.release_handle()` on the bound thread, or
            `std::noop_coroutine()` if `c` is empty or discarded at shutdown.

        @throws std::system_error Thrown with @ref error::async_not_supported
            when `c` is non-empty and called from a non-bound thread while
            the context is open, leaving `c` held by the caller.
    */
    std::coroutine_handle<>
    dispatch(coro_chain&& c) const;
#endif

    /** Reject deferred posting while open, or discard `w` after shutdown.

        If `context().is_shutdown()` is `true`, moves `w` out and resets it
        without throwing, honoring the @ref Executor shutdown contract.
        Otherwise leaves `w` intact in the caller and throws
        `std::system_error` carrying @ref error::async_not_supported
        (matching `std::errc::operation_not_supported` and
        `std::errc::not_supported`). When invoked inside a
        `noexcept` coroutine suspension path, throwing calls
        `std::terminate`.

        @param w The work item; discarded after shutdown, or left unmodified
            when throwing.

        @throws std::system_error Thrown with @ref error::async_not_supported
            whenever `!context().is_shutdown()`.
    */
    BOOST_CAPY_DECL
    void
    post(work_item&& w) const;

    /** Compare two synchronous executors for equality.

        @param other The executor to compare against.

        @return `true` if both executors refer to the same @ref sync_context
            and bound thread.
    */
    bool
    operator==(sync_executor const& other) const noexcept
    {
        return ctx_ == other.ctx_ && tid_ == other.tid_;
    }

private:
    sync_context* ctx_ = nullptr;
    std::thread::id tid_{};
};

/** Execution context identifying synchronous-only execution under `run_sync`.

    Contains no event loop or worker queue. I/O awaitables that submit work
    directly to an asynchronous reactor or kernel queue can detect a
    synchronous caller by testing
    `env->executor.context().target<capy::sync_context>() != nullptr` and
    fail fast with @ref error::async_not_supported instead of suspending
    forever.

    By default, `get_frame_allocator()` returns @ref get_recycling_memory_resource.

    @par Thread Safety
    Distinct objects: Safe.
    Shared objects: Safe for @ref get_executor and service lookup.
    Unsafe for destruction or @ref set_frame_allocator.

    @par Example
    @par !example example

    @see @ref sync_executor, @ref get_sync_context, @ref run_sync
*/
class BOOST_CAPY_DECL sync_context
    : public execution_context
{
public:
    /// The executor type returned by @ref get_executor.
    using executor_type = sync_executor;

    /** Construct a synchronous execution context.

        Records `sync_context` as the dynamic context type for
        @ref execution_context::target.
    */
    sync_context();

    /// Shut down and destroy registered services.
    ~sync_context();

    /** Return a `sync_executor` bound to this context and the calling thread.

        @return A @ref sync_executor associated with `*this` and the calling thread.
    */
    sync_executor
    get_executor() const noexcept;
};

#if BOOST_CAPY_HAS_COROUTINES
inline std::coroutine_handle<>
sync_executor::dispatch(coro_chain&& c) const
{
    if(ctx_->is_shutdown())
    {
        coro_chain local(std::move(c));
        local.reset();
        return std::noop_coroutine();
    }
    if(!c)
        return std::noop_coroutine();
    if(running_in_this_thread())
        return c.release_handle();
    post(std::move(c));
    return std::noop_coroutine(); // LCOV_EXCL_LINE
}
#endif

/** Return the process-wide `sync_context`, creating it on first use.

    Used by @ref run_sync to supply the @ref sync_executor stored in the
    launched coroutine's @ref await_context.

    @par Thread Safety
    Safe to call from any thread.

    @return A reference to the process-wide @ref sync_context.

    @see @ref sync_context, @ref sync_executor, @ref run_sync
*/
BOOST_CAPY_DECL auto
get_sync_context() -> sync_context&;

#if BOOST_CAPY_HAS_COROUTINES

namespace detail {

template<typename Task>
using sync_result_t = std::remove_cvref_t<awaitable_result_t<Task>>;

struct sync_op : frame_cb
{
    std::atomic<bool> done_{false};
    std::thread::id tid_;
    sync_executor ex_;
    chain_state chain_;
    await_context env_;

    static void
    do_resume(frame_cb* p)
    {
        auto* self = static_cast<sync_op*>(p);
        if(std::this_thread::get_id() != self->tid_)
            std::terminate(); // LCOV_EXCL_LINE
        self->done_.store(true, std::memory_order_release);
    }

    static void
    do_destroy(frame_cb*) noexcept // LCOV_EXCL_LINE
    {
    } // LCOV_EXCL_LINE

    sync_op(
        sync_executor ex,
        std::stop_token const& st,
        std::pmr::memory_resource* mr) noexcept
        : frame_cb(frame_cb_target<&do_resume, &do_destroy>{})
        , tid_(std::this_thread::get_id())
        , ex_(ex)
    {
        auto h = this->handle();
        env_ = {ex_, st, mr, &chain_};
        chain_.bind(h, env_.executor, mr);
    }
};

BOOST_CAPY_MSVC_WARNING_PUSH
BOOST_CAPY_MSVC_WARNING_DISABLE(4324)

template<class Alloc>
class [[nodiscard]] run_sync_wrapper
{
    sync_executor ex_;
    std::stop_token st_;
    frame_memory_resource<Alloc> resource_;
    std::pmr::memory_resource* saved_tls_;
    bool used_ = false;

    template<ContextRunnable Task>
    auto
    invoke(Task& t) -> sync_result_t<Task>
    {
        using R = sync_result_t<Task>;

        if(std::exchange(used_, true) || !ex_.running_in_this_thread())
            std::terminate(); // LCOV_EXCL_LINE

        auto task_h = t.handle();
        BOOST_CAPY_ASSERT(task_h && !task_h.done());
        auto& promise = task_h.promise();
        t.release();

        auto* const mr = resource_.get();
        sync_op op(ex_, st_, mr);
        promise.set_continuation(op.handle());
        promise.set_environment(&op.env_);

        // Explicit try/catch ensures MSVC /O2 emits unwind tables
        // around __builtin_coro_resume.
        try
        {
            task_h.resume();
        }
        catch(...) // LCOV_EXCL_LINE
        {
            task_h.destroy(); // LCOV_EXCL_LINE
            throw; // LCOV_EXCL_LINE
        }

        if(!op.done_.load(std::memory_order_acquire) || op.chain_.abandoned())
            std::terminate(); // LCOV_EXCL_LINE

        struct frame_guard
        {
            std::coroutine_handle<> h;
            ~frame_guard() noexcept
            {
                h.destroy();
            }
        } guard{task_h};

        if(auto ep = promise.exception())
            std::rethrow_exception(ep);

        if constexpr (!std::is_void_v<R>)
            return promise.result();
    }

public:
    run_sync_wrapper(
        sync_executor ex,
        std::stop_token st,
        Alloc a)
        : ex_(ex)
        , st_(std::move(st))
        , resource_(std::move(a))
        , saved_tls_(get_current_frame_allocator())
    {
        set_current_frame_allocator(resource_.get());
    }

    ~run_sync_wrapper()
    {
        set_current_frame_allocator(saved_tls_);
    }

    run_sync_wrapper(run_sync_wrapper const&) = delete;
    run_sync_wrapper(run_sync_wrapper&&) = delete;
    run_sync_wrapper& operator=(run_sync_wrapper const&) = delete;
    run_sync_wrapper& operator=(run_sync_wrapper&&) = delete;

    template<ContextRunnable Task>
        requires detail::is_results_v<sync_result_t<Task>>
    [[nodiscard]] auto
    operator()(Task t) && -> sync_result_t<Task>
    {
        return invoke(t);
    }

    template<ContextRunnable Task>
        requires (!detail::is_results_v<sync_result_t<Task>>)
    auto
    operator()(Task t) && -> sync_result_t<Task>
    {
        return invoke(t);
    }
};

BOOST_CAPY_MSVC_WARNING_POP

} // namespace detail

/** Produce a launcher that runs a synchronous coroutine inline and returns its result.

    Executes a @ref ContextRunnable task to completion on the calling
    thread using @ref get_sync_context and its frame allocator
    (@ref get_recycling_memory_resource by default), returning the task's
    result directly (or `void` for `task<void>`) and rethrowing any
    unhandled exception.

    Construct the task directly inside the second call of the two-call
    expression `run_sync()(my_task())` so its coroutine frame is allocated
    after the thread-local frame allocator is installed. Place
    allocator-overriding launches in separate full-expressions; storing a
    launcher and interleaving another launcher violates LIFO thread-local
    allocator restoration. The returned launcher is single-use and bound
    to the thread that created it; invoking it a second time or from
    another thread calls `std::terminate`.

    Calling `post()` directly on the task's @ref sync_executor throws
    `std::system_error` with @ref error::async_not_supported, which
    `run_sync` rethrows if uncaught by the coroutine body. If an exception
    escapes a `noexcept` suspension point (`await_suspend`), if completion
    arrives off the calling thread, or if the task remains suspended when
    resumption returns, `std::terminate` is called.

    @par Thread Safety
    Safe to call concurrently from multiple threads on distinct tasks.
    Each returned launcher must be invoked and destroyed on the thread
    that created it.

    @par Example
    @par !example example_1

    @return A single-use rvalue-callable launcher accepting any @ref ContextRunnable.

    @see @ref task, @ref immediate, @ref sync_context, @ref run_async
*/
[[nodiscard]] inline auto
run_sync()
{
    auto& ctx = get_sync_context();
    return detail::run_sync_wrapper<std::pmr::memory_resource*>(
        ctx.get_executor(),
        std::stop_token{},
        ctx.get_frame_allocator());
}

/** Produce a launcher that runs a synchronous coroutine inline with a stop token.

    Propagates `st` through the launched coroutine's @ref await_context so
    synchronous steps can inspect `co_await this_coro::stop_token`.
    Allocates frames from `get_sync_context().get_frame_allocator()`.

    Construct the task directly inside `run_sync(st)(my_task())`.

    @par Example
    @par !example example_2

    @param st The stop token propagated to the coroutine chain.

    @return A single-use rvalue-callable launcher accepting any @ref ContextRunnable.

    @see @ref run_sync, @ref this_coro::stop_token
*/
[[nodiscard]] inline auto
run_sync(std::stop_token st)
{
    auto& ctx = get_sync_context();
    return detail::run_sync_wrapper<std::pmr::memory_resource*>(
        ctx.get_executor(),
        std::move(st),
        ctx.get_frame_allocator());
}

/** Produce a launcher that runs a synchronous coroutine inline with a memory resource.

    Allocates coroutine frames from `mr` for the duration of the synchronous
    call. Place allocator-overriding launches in separate full-expressions.

    Construct the task directly inside `run_sync(mr)(my_task())`.

    @pre `mr != nullptr`, and `*mr` outlives the call and every coroutine
        frame allocated from it (including any lazy child task returned
        as the result).

    @par Example
    @par !example example_3

    @param mr The memory resource used for coroutine frame allocation.

    @return A single-use rvalue-callable launcher accepting any @ref ContextRunnable.

    @see @ref run_sync, @ref recycling_memory_resource
*/
[[nodiscard]] inline auto
run_sync(std::pmr::memory_resource* mr)
{
    BOOST_CAPY_ASSERT(mr != nullptr);
    return detail::run_sync_wrapper<std::pmr::memory_resource*>(
        get_sync_context().get_executor(),
        std::stop_token{},
        mr);
}

/** Produce a launcher that runs a synchronous coroutine inline with an allocator.

    Adapts a copy of `alloc` inside the temporary launcher on the stack,
    which lives only until the end of the full-expression. Place
    allocator-overriding launches in separate full-expressions.

    Construct the task directly inside `run_sync(alloc)(my_task())`.

    @pre Every coroutine frame allocated from `alloc` during the call
        completes and is destroyed before the full-expression ends (do
        not return an unawaited lazy child task allocated through this
        overload).

    @par Example
    @par !example example_4

    @tparam Alloc A copy-constructible standard allocator type.

    @param alloc The allocator used for coroutine frame allocation.

    @return A single-use rvalue-callable launcher accepting any @ref ContextRunnable.

    @see @ref run_sync
*/
template<detail::Allocator Alloc>
[[nodiscard]] auto
run_sync(Alloc alloc)
{
    return detail::run_sync_wrapper<Alloc>(
        get_sync_context().get_executor(),
        std::stop_token{},
        std::move(alloc));
}

/** Produce a launcher that runs a synchronous coroutine inline with `st` and `mr`.

    Propagates `st` to the coroutine chain and allocates frames from `mr`.
    Place allocator-overriding launches in separate full-expressions.

    Construct the task directly inside `run_sync(st, mr)(my_task())`.

    @pre `mr != nullptr`, and `*mr` outlives the call and every coroutine
        frame allocated from it (including any lazy child task returned
        as the result).

    @param st The stop token propagated to the coroutine chain.
    @param mr The memory resource used for coroutine frame allocation.

    @return A single-use rvalue-callable launcher accepting any @ref ContextRunnable.

    @see @ref run_sync
*/
[[nodiscard]] inline auto
run_sync(std::stop_token st, std::pmr::memory_resource* mr)
{
    BOOST_CAPY_ASSERT(mr != nullptr);
    return detail::run_sync_wrapper<std::pmr::memory_resource*>(
        get_sync_context().get_executor(),
        std::move(st),
        mr);
}

/** Produce a launcher that runs a synchronous coroutine inline with `st` and `alloc`.

    Propagates `st` to the coroutine chain and adapts a copy of `alloc`
    inside the temporary launcher on the stack, which lives only until
    the end of the full-expression. Place allocator-overriding launches
    in separate full-expressions.

    Construct the task directly inside `run_sync(st, alloc)(my_task())`.

    @pre Every coroutine frame allocated from `alloc` during the call
        completes and is destroyed before the full-expression ends (do
        not return an unawaited lazy child task allocated through this
        overload).

    @tparam Alloc A copy-constructible standard allocator type.

    @param st The stop token propagated to the coroutine chain.
    @param alloc The allocator used for coroutine frame allocation.

    @return A single-use rvalue-callable launcher accepting any @ref ContextRunnable.

    @see @ref run_sync
*/
template<detail::Allocator Alloc>
[[nodiscard]] auto
run_sync(std::stop_token st, Alloc alloc)
{
    return detail::run_sync_wrapper<Alloc>(
        get_sync_context().get_executor(),
        std::move(st),
        std::move(alloc));
}

#endif // BOOST_CAPY_HAS_COROUTINES

} // namespace capy
} // namespace boost

#endif
