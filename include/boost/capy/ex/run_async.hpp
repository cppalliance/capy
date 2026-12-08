//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_RUN_ASYNC_HPP
#define BOOST_CAPY_RUN_ASYNC_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/detail/run.hpp>
#include <boost/capy/detail/run_callbacks.hpp>
#include <boost/capy/concept/executor.hpp>
#include <boost/capy/concept/context_runnable.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/frame_allocator.hpp>
#include <boost/capy/ex/frame_cb.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/ex/recycling_memory_resource.hpp>
#include <boost/capy/ex/work_guard.hpp>

#include <coroutine>
#include <cstring>
#include <exception>
#include <memory_resource>
#include <new>
#include <stop_token>
#include <type_traits>

namespace boost {
namespace capy {
namespace detail {

/** Match types usable as `run_async` completion handlers.

    Excludes the types meaningful to the other `run_async` parameters.
    A stop token, memory resource pointer, or allocator argument
    therefore selects its dedicated overload by conversion. It does not
    deduce as an exact-match handler.
*/
template<class H>
concept RunAsyncHandler =
    !std::is_convertible_v<H, std::pmr::memory_resource*> &&
    !std::is_convertible_v<H, std::stop_token> &&
    !Allocator<H>;

/** Non-coroutine root operation state for `run_async`.

    Allocated BEFORE the task (via C++17 postfix evaluation order)
    using `Alloc` and serves as the task's continuation via an
    embedded `frame_cb` prefix at offset 0. When the task completes
    at `final_suspend`, symmetric transfer invokes `do_resume`, which
    runs the completion handler, destroys the task frame, frees this
    operation state, and releases the executor `work_guard`.

    For value-type allocators, `run_async_op` stores a `frame_memory_resource`
    wrapping the allocator. For `memory_resource*`, it stores the pointer
    directly.

    @tparam Ex The executor type.
    @tparam Handlers The handler type (`default_handler` or `handler_pair`).
    @tparam Alloc The allocator type (value type or `std::pmr::memory_resource*`).
*/
template<class Ex, class Handlers, class Alloc>
struct run_async_op : frame_cb
{
    using invoke_fn = void(*)(void*, Handlers&);
    using unit_alloc = typename std::allocator_traits<Alloc>
        ::template rebind_alloc<frame_unit>;

    static_assert(
        alignof(unit_alloc) <= frame_alignment,
        "Alloc must not be over-aligned");

    Ex ex_;
    Handlers handlers_;
    frame_memory_resource<Alloc> resource_;
    await_context env_;
    invoke_fn invoke_ = nullptr;
    void* task_promise_ = nullptr;
    std::coroutine_handle<> task_h_;
    chain_state chain_;

    run_async_op(Ex& ex, Handlers& h, unit_alloc&& ua) noexcept
        : frame_cb(frame_cb_target<&do_resume, &do_destroy>{})
        , ex_(std::move(ex))
        , handlers_(std::move(h))
        , resource_(unit_alloc_tag{}, std::move(ua))
    {
        ex_.on_work_started();
    }

    static run_async_op*
    create(Ex& ex, Handlers& h, Alloc& a)
    {
        unit_alloc ua(std::move(a));
        void* raw = ua.allocate(frame_units(sizeof(run_async_op)));
        return ::new(raw) run_async_op(ex, h, std::move(ua));
    }

    static void
    destroy_and_deallocate(run_async_op* op) noexcept
    {
        // Move executor out before freeing `op` so on_work_finished()
        // cannot unblock join() while `op` is still being deallocated.
        Ex ex(std::move(op->ex_));
        unit_alloc ua(std::move(op->resource_.unit_allocator()));
        op->~run_async_op();
        ua.deallocate(
            reinterpret_cast<frame_unit*>(op),
            frame_units(sizeof(run_async_op)));
        ex.on_work_finished();
    }

    static void
    do_resume(frame_cb* p)
    {
        auto* op = static_cast<run_async_op*>(p);
        struct op_guard
        {
            run_async_op* op;
            ~op_guard() noexcept
            {
                if(op->task_h_)
                    std::exchange(op->task_h_, nullptr).destroy();
                destroy_and_deallocate(op);
            }
        };
        try
        {
            op_guard guard{op};
            // Resumed with the task unfinished: the segment was abandoned, and
            // destroying the task unwinds it without calling a handler.
            if(!op->chain_.abandoned())
            {
                set_current_frame_allocator(nullptr);
                op->invoke_(op->task_promise_, op->handlers_);
            }
        }
        catch(...)
        {
            // An exception reaches here only by escaping a handler: a handler
            // that threw, or the default handler rethrowing an otherwise
            // unhandled task exception. Fail fast.
            std::terminate(); // LCOV_EXCL_LINE
        }
    }

    static void
    do_destroy(frame_cb* p) noexcept
    {
        auto* op = static_cast<run_async_op*>(p);
        if(op->task_h_)
            std::exchange(op->task_h_, nullptr).destroy();
        destroy_and_deallocate(op);
    }

    std::pmr::memory_resource*
    get_resource() noexcept
    {
        return &resource_;
    }

    template<ContextRunnable Task>
    static void invoke_impl(void* p, Handlers& h)
    {
        using R = decltype(std::declval<Task&>().await_resume());
        auto& promise = *static_cast<typename Task::promise_type*>(p);
        if(promise.exception())
            h(promise.exception());
        else if constexpr(std::is_void_v<R>)
            h();
        else
            h(std::move(promise.result()));
    }
};

/** Specialization for `memory_resource*` - stores pointer directly.

    Avoids double indirection when the user passes a `memory_resource*`.
*/
template<class Ex, class Handlers>
struct run_async_op<Ex, Handlers, std::pmr::memory_resource*> : frame_cb
{
    using invoke_fn = void(*)(void*, Handlers&);

    Ex ex_;
    Handlers handlers_;
    std::pmr::memory_resource* mr_;
    await_context env_;
    invoke_fn invoke_ = nullptr;
    void* task_promise_ = nullptr;
    std::coroutine_handle<> task_h_;
    chain_state chain_;

    run_async_op(
        Ex& ex, Handlers& h, std::pmr::memory_resource* mr) noexcept
        : frame_cb(frame_cb_target<&do_resume, &do_destroy>{})
        , ex_(std::move(ex))
        , handlers_(std::move(h))
        , mr_(mr)
    {
        ex_.on_work_started();
    }

    static run_async_op*
    create(Ex& ex, Handlers& h, std::pmr::memory_resource* mr)
    {
        static auto* const rmr = get_recycling_memory_resource();
        void* raw;
        if(mr == rmr)
            raw = static_cast<recycling_memory_resource*>(mr)
                ->allocate_fast(sizeof(run_async_op), frame_alignment);
        else
            raw = mr->allocate(sizeof(run_async_op), frame_alignment);
        return ::new(raw) run_async_op(ex, h, mr);
    }

    static void
    destroy_and_deallocate(run_async_op* op) noexcept
    {
        static auto* const rmr = get_recycling_memory_resource();
        Ex ex(std::move(op->ex_));
        auto* mr = op->mr_;
        op->~run_async_op();
        if(mr == rmr)
            static_cast<recycling_memory_resource*>(mr)
                ->deallocate_fast(op, sizeof(run_async_op), frame_alignment);
        else
            mr->deallocate(op, sizeof(run_async_op), frame_alignment);
        ex.on_work_finished();
    }

    static void
    do_resume(frame_cb* p)
    {
        auto* op = static_cast<run_async_op*>(p);
        struct op_guard
        {
            run_async_op* op;
            ~op_guard() noexcept
            {
                if(op->task_h_)
                    std::exchange(op->task_h_, nullptr).destroy();
                destroy_and_deallocate(op);
            }
        };
        try
        {
            op_guard guard{op};
            if(!op->chain_.abandoned())
            {
                set_current_frame_allocator(nullptr);
                op->invoke_(op->task_promise_, op->handlers_);
            }
        }
        catch(...)
        {
            std::terminate(); // LCOV_EXCL_LINE
        }
    }

    static void
    do_destroy(frame_cb* p) noexcept
    {
        auto* op = static_cast<run_async_op*>(p);
        if(op->task_h_)
            std::exchange(op->task_h_, nullptr).destroy();
        destroy_and_deallocate(op);
    }

    std::pmr::memory_resource*
    get_resource() noexcept
    {
        return mr_;
    }

    template<ContextRunnable Task>
    static void invoke_impl(void* p, Handlers& h)
    {
        using R = decltype(std::declval<Task&>().await_resume());
        auto& promise = *static_cast<typename Task::promise_type*>(p);
        if(promise.exception())
            h(promise.exception());
        else if constexpr(std::is_void_v<R>)
            h();
        else
            h(std::move(promise.result()));
    }
};

} // namespace detail

/** Installs the frame allocator, then starts the task on the executor when called once.

    This wrapper holds the start state: the executor, stop token, and
    completion handlers. The start state is allocated when the wrapper
    is constructed, before the task argument is evaluated (C++17
    postfix evaluation order).

    The rvalue ref-qualifier on `operator()` ensures the wrapper can only
    be used as a temporary, preventing misuse that would violate LIFO ordering.

    @par Thread Safety
    The wrapper itself should only be used from one thread. The
    completion handlers may be invoked from any thread where the
    executor schedules work.

    @warning **Always construct the task as the direct argument of the
    two-call expression `run_async(ex)(task)`.** The wrapper's constructor
    installs the frame allocator in thread-local storage. The task's
    `operator new` reads that thread-local state. Each of the following
    splits allocates the task's coroutine frame under the wrong
    allocator, silently, with no compile error.
    @li *Preconstructed task.* Passing a task constructed earlier, as
        in `auto t = my_task(); run_async(ex)(std::move(t));`. A
        moved-from local, or a task returned from an earlier statement,
        is the same case. The frame exists before the allocator is
        installed.
    @li *Wrapper function.* Forwarding the task through a helper that
        itself performs the two-call pattern constructs the task as an
        argument to the helper. It is therefore constructed before the
        helper's body runs, and so before `run_async` runs. An example is
        `submit(ex, my_task())`, where `submit` calls
        `run_async(ex)(std::forward<Task>(t))` internally.
    @li *Suspended argument.* Evaluating a `co_await` inside the task
        argument expression, as in `run_async(ex)(make_task(co_await op()))`,
        suspends while the wrapper holds thread-local storage. Resuming
        from that `co_await` restores the enclosing coroutine's allocator
        in TLS before `make_task()` runs.

    Storing the wrapper itself (`auto w = run_async(ex);`) compiles,
    because guaranteed copy elision constructs `w` in place. Calling it
    as an lvalue, `w(my_task())`, does not compile.
    `std::move(w)(my_task())` compiles. It allocates from the right
    resource only if nothing changes the thread-local frame allocator
    in between. Creating or destroying another wrapper changes it, as
    does any `co_await` or task start.

    Completion handlers run after the launched chain completes, with the
    thread-local frame allocator cleared to `nullptr`. A coroutine
    constructed directly inside a handler allocates from
    `std::pmr::get_default_resource()` unless started inside a new
    `run_async` call.

    See the Custom Executors and Frame Allocators guide
    (`doc/modules/ROOT/pages/4.extending/4b.executors-and-allocators.adoc`) for the full
    C++17-evaluation-order rationale behind this constraint.

    @pre `ex` (and, when `Ex` is @ref executor_ref or an @ref any_executor
    wrapping `executor_ref`, the concrete executor it refers to) remains
    valid until the launched task completes or unwinds. Avoid passing
    `co_await this_coro::executor` to spawn a detached task that can
    outlive the calling segment; pass a concrete executor, an
    `any_executor` built from a concrete executor, or `*ex.target<T>()`.

    @par Example
    @par !example example


    @tparam Ex The executor type satisfying the `Executor` concept.
    @tparam Handlers The handler type (default_handler or handler_pair).
    @tparam Alloc The allocator type (value type or memory_resource*).

    @see @ref run_async, @ref this_coro::executor
*/
template<Executor Ex, class Handlers, class Alloc>
class [[nodiscard]] run_async_wrapper
{
    using op_type = detail::run_async_op<Ex, Handlers, Alloc>;

    op_type* op_;
    std::stop_token st_;
    std::pmr::memory_resource* saved_tls_;

public:
    /** Construct the wrapper and install the frame allocator.

        Builds the start state and saves the current thread-local frame
        allocator. Then installs the start state's resource as the new
        thread-local allocator. The task frame, evaluated as the argument
        to @ref operator(), is therefore allocated from that resource.

        @note When `Alloc` is not `std::pmr::memory_resource*` it must be
        nothrow move constructible (enforced by a `static_assert`), which
        is what allows this constructor to be `noexcept`. If allocating
        the start state throws, `std::terminate` is called.

        @param ex The executor on which the task runs.
        @param st The stop token for cooperative cancellation.
        @param h The completion handlers.
        @param a The allocator for frame allocation.
    */
    run_async_wrapper(
        Ex ex,
        std::stop_token st,
        Handlers h,
        Alloc a) noexcept
        : op_(op_type::create(ex, h, a))
        , st_(std::move(st))
        , saved_tls_(get_current_frame_allocator())
    {
        if constexpr (!std::is_same_v<Alloc, std::pmr::memory_resource*>)
        {
            static_assert(
                std::is_nothrow_move_constructible_v<Alloc>,
                "Allocator must be nothrow move constructible");
        }
        // Set TLS before task argument is evaluated
        set_current_frame_allocator(op_->get_resource());
    }

    /** Restore the previously installed frame allocator.

        Resets the thread-local frame allocator to the value saved at
        construction. A stale pointer to the start state's resource
        therefore does not outlive the execution context that owns it.
        If no task was started, for example because evaluating the task
        argument threw, the unused start state is destroyed, releasing
        the executor's work.
    */
    ~run_async_wrapper()
    {
        if(op_)
        {
            if(op_->task_h_)
                std::exchange(op_->task_h_, nullptr).destroy();
            op_type::destroy_and_deallocate(op_);
        }
        set_current_frame_allocator(saved_tls_);
    }

    // Non-copyable, non-movable (must be used immediately)

    /** Copy construction is disabled; the wrapper must be used immediately.

        @param other The wrapper that would be copied.
    */
    run_async_wrapper(run_async_wrapper const& other) = delete;

    /** Move construction is disabled; the wrapper must be used immediately.

        @param other The wrapper that would be moved from.
    */
    run_async_wrapper(run_async_wrapper&& other) = delete;

    /** Copy assignment is disabled; the wrapper must be used immediately.

        @param other The wrapper that would be assigned from.

        @return A reference to `*this`.
    */
    run_async_wrapper& operator=(run_async_wrapper const& other) = delete;

    /** Move assignment is disabled; the wrapper must be used immediately.

        @param other The wrapper that would be moved from.

        @return A reference to `*this`.
    */
    run_async_wrapper& operator=(run_async_wrapper&& other) = delete;

    /** Start the task for execution.

        This operator accepts a task and starts it on the executor.
        The rvalue ref-qualifier ensures the wrapper is consumed, enforcing
        correct LIFO destruction order.

        The `await_context` constructed for the task is owned by the start
        state and is guaranteed to outlive the task and all awaitables
        in its chain. Awaitables may store `await_context const*` without concern
        for dangling references.

        @throws Any exception thrown by the executor's `dispatch`. The
            task is then destroyed without running, and the executor's
            work is released.

        @tparam Task A type satisfying @ref ContextRunnable.

        @param t The task to execute. Ownership passes to the wrapper's
                 start state, which destroys the task after it completes.
    */
    template<ContextRunnable Task>
    void operator()(Task t) &&
    {
        auto task_h = t.handle();
        auto& task_promise = task_h.promise();
        t.release();

        auto* op = op_;
        auto op_h = op->handle();

        // Inject Task-specific invoke function
        op->invoke_ = op_type::template invoke_impl<Task>;
        op->task_promise_ = &task_promise;
        op->task_h_ = task_h;

        // Setup task's continuation to return to run_async_op
        task_promise.set_continuation(op_h);
        op->env_ = {op->ex_, st_, op->get_resource(), &op->chain_};
        task_promise.set_environment(&op->env_);

        // Start task through executor.
        // safe_resume is not needed here: TLS is already saved in the
        // constructor (saved_tls_) and restored in the destructor.
        // If dispatch throws, the destructor destroys op_
        // and the unstarted task with it.
        auto task_chain = op->chain_.bind_and_park(
            op_h, task_h, op->ex_, op->get_resource());
        std::coroutine_handle<> next;
        try
        {
            next = op->ex_.dispatch(std::move(task_chain));
        }
        catch(...)
        {
            std::ignore = task_chain.release_handle();
            throw;
        }
        // From here the op destroys itself when the task ends.
        op_ = nullptr;
        next.resume();
    }
};

// Executor only (uses the execution context's frame allocator)

/** Bind an executor to produce a launcher. Invoke the launcher with a task to start it.

    Use this to start execution of a `task<T>` that was created lazily.
    The returned wrapper must be immediately invoked with the task;
    storing the wrapper and calling it later violates LIFO ordering.

    Allocates coroutine frames from the execution context's frame
    allocator (see @ref execution_context::get_frame_allocator).

    With no completion handlers, the result is discarded. An unhandled
    exception thrown by the task calls `std::terminate`. To catch it
    instead, pass an error handler that receives it as an
    `exception_ptr`, or `co_await` the work inside a coroutine.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @pre `ex` is stored in the start state and used through task
    completion and `on_work_finished()`. When `Ex` is @ref executor_ref
    (or an @ref any_executor wrapping `executor_ref`), the referenced
    concrete executor must outlive the launched task. Avoid passing
    `co_await this_coro::executor` when the launched task can outlive
    the calling segment.

    @par Thread Safety
    The wrapper itself should only be used from one thread.

    @par Example
    @par !example example_1


    @param ex The executor to execute the task on.

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task, @ref Executor, @ref run_async_wrapper, @ref this_coro::executor
*/
template<Executor Ex>
[[nodiscard]] auto
run_async(Ex ex)
{
    auto* mr = ex.context().get_frame_allocator();
    return run_async_wrapper<Ex, detail::default_handler, std::pmr::memory_resource*>(
        std::move(ex),
        std::stop_token{},
        detail::default_handler{},
        mr);
}

/** Bind an executor and a result handler to produce a launcher. Invoke the launcher with a task to start it.

    Allocates coroutine frames from the execution context's frame
    allocator (see @ref execution_context::get_frame_allocator).

    The completion handler `h1` is called with the task's result on
    success. If `h1` is also invocable with `std::exception_ptr`, it
    handles exceptions too. Otherwise, an unhandled exception calls
    `std::terminate`.

    If the task is abandoned before it completes, as a context's
    teardown does, no completion handler is called. The handlers are
    destroyed with it.

    `H1` must be nothrow move constructible; this is checked at
    compile time. A completion handler that throws calls
    `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @par Thread Safety
    The wrapper itself should only be used from one thread. The
    completion handlers may be invoked from any thread where the
    executor schedules work.

    @par Example
    @par !example example_2


    @param ex The executor to execute the task on.
    @param h1 The completion handler for the result and, optionally,
        the exception.

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex, class H1>
    requires detail::RunAsyncHandler<H1>
[[nodiscard]] auto
run_async(Ex ex, H1 h1)
{
    auto* mr = ex.context().get_frame_allocator();
    return run_async_wrapper<Ex, detail::handler_pair<H1, detail::default_handler>, std::pmr::memory_resource*>(
        std::move(ex),
        std::stop_token{},
        detail::handler_pair<H1, detail::default_handler>{std::move(h1)},
        mr);
}

/** Bind an executor and separate result and error handlers to produce a launcher. Invoke the launcher with a task to start it.

    Allocates coroutine frames from the execution context's frame
    allocator (see @ref execution_context::get_frame_allocator).

    The completion handler `h1` is called with the task's result on
    success, and `h2` is called with the `std::exception_ptr` on
    failure.

    If the task is abandoned before it completes, as a context's
    teardown does, no completion handler is called. The handlers are
    destroyed with it.

    `H1` and `H2` must be nothrow move constructible; this is checked at
    compile time. A completion handler that throws calls
    `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @par Thread Safety
    The wrapper itself should only be used from one thread. The
    completion handlers may be invoked from any thread where the
    executor schedules work.

    @par Example
    @par !example example_3


    @param ex The executor to execute the task on.
    @param h1 The completion handler to invoke with the result on success.
    @param h2 The completion handler to invoke with the exception on failure.

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex, class H1, class H2>
    requires (detail::RunAsyncHandler<H1> && detail::RunAsyncHandler<H2>)
[[nodiscard]] auto
run_async(Ex ex, H1 h1, H2 h2)
{
    auto* mr = ex.context().get_frame_allocator();
    return run_async_wrapper<Ex, detail::handler_pair<H1, H2>, std::pmr::memory_resource*>(
        std::move(ex),
        std::stop_token{},
        detail::handler_pair<H1, H2>{std::move(h1), std::move(h2)},
        mr);
}

// Ex + stop_token

/** Bind an executor and a stop token to produce a launcher. Invoke the launcher with a task to start it.

    The stop token is propagated to the task for cooperative
    cancellation.

    Allocates coroutine frames from the execution context's frame
    allocator (see @ref execution_context::get_frame_allocator).

    With no completion handlers, the result is discarded and an
    unhandled exception calls `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @par Thread Safety
    The wrapper itself should only be used from one thread.

    @par Example
    @par !example example_4


    @param ex The executor to execute the task on.
    @param st The stop token for cooperative cancellation.

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex>
[[nodiscard]] auto
run_async(Ex ex, std::stop_token st)
{
    auto* mr = ex.context().get_frame_allocator();
    return run_async_wrapper<Ex, detail::default_handler, std::pmr::memory_resource*>(
        std::move(ex),
        std::move(st),
        detail::default_handler{},
        mr);
}

/** Bind an executor, a stop token, and a result handler to produce a launcher. Invoke the launcher with a task to start it.

    The stop token is propagated to the task for cooperative
    cancellation.

    Allocates coroutine frames from the execution context's frame
    allocator (see @ref execution_context::get_frame_allocator).

    The completion handler `h1` is called with the task's result on
    success. If `h1` is also invocable with `std::exception_ptr`, it
    handles exceptions too. Otherwise, an unhandled exception calls
    `std::terminate`.

    If the task is abandoned before it completes, as a context's
    teardown does, no completion handler is called. The handlers are
    destroyed with it.

    `H1` must be nothrow move constructible; this is checked at
    compile time. A completion handler that throws calls
    `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @par Thread Safety
    The wrapper itself should only be used from one thread. The
    completion handlers may be invoked from any thread where the
    executor schedules work.

    @param ex The executor to execute the task on.
    @param st The stop token for cooperative cancellation.
    @param h1 The completion handler for the result and, optionally,
        the exception.

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex, class H1>
    requires detail::RunAsyncHandler<H1>
[[nodiscard]] auto
run_async(Ex ex, std::stop_token st, H1 h1)
{
    auto* mr = ex.context().get_frame_allocator();
    return run_async_wrapper<Ex, detail::handler_pair<H1, detail::default_handler>, std::pmr::memory_resource*>(
        std::move(ex),
        std::move(st),
        detail::handler_pair<H1, detail::default_handler>{std::move(h1)},
        mr);
}

/** Bind an executor, a stop token, and separate result and error handlers to produce a launcher. Invoke the launcher with a task to start it.

    The stop token is propagated to the task for cooperative
    cancellation.

    Allocates coroutine frames from the execution context's frame
    allocator (see @ref execution_context::get_frame_allocator).

    The completion handler `h1` is called with the task's result on
    success, and `h2` is called with the `std::exception_ptr` on
    failure.

    If the task is abandoned before it completes, as a context's
    teardown does, no completion handler is called. The handlers are
    destroyed with it.

    `H1` and `H2` must be nothrow move constructible; this is checked at
    compile time. A completion handler that throws calls
    `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @par Thread Safety
    The wrapper itself should only be used from one thread. The
    completion handlers may be invoked from any thread where the
    executor schedules work.

    @param ex The executor to execute the task on.
    @param st The stop token for cooperative cancellation.
    @param h1 The completion handler to invoke with the result on success.
    @param h2 The completion handler to invoke with the exception on failure.

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex, class H1, class H2>
    requires (detail::RunAsyncHandler<H1> && detail::RunAsyncHandler<H2>)
[[nodiscard]] auto
run_async(Ex ex, std::stop_token st, H1 h1, H2 h2)
{
    auto* mr = ex.context().get_frame_allocator();
    return run_async_wrapper<Ex, detail::handler_pair<H1, H2>, std::pmr::memory_resource*>(
        std::move(ex),
        std::move(st),
        detail::handler_pair<H1, H2>{std::move(h1), std::move(h2)},
        mr);
}

// Ex + memory_resource*

/** Bind an executor and a memory resource to produce a launcher. Invoke the launcher with a task to start it.

    Coroutine frames are allocated from `mr`.

    With no completion handlers, the result is discarded and an
    unhandled exception calls `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @pre `mr` is not null and outlives the launched operation
    (the returned wrapper, start state, and every task started through
    it) until completion or abandonment finishes.

    @par Thread Safety
    The wrapper itself should only be used from one thread.

    @param ex The executor to execute the task on.
    @param mr The memory resource for frame allocation.

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex>
[[nodiscard]] auto
run_async(Ex ex, std::pmr::memory_resource* mr)
{
    return run_async_wrapper<Ex, detail::default_handler, std::pmr::memory_resource*>(
        std::move(ex),
        std::stop_token{},
        detail::default_handler{},
        mr);
}

/** Bind an executor, a memory resource, and a result handler to produce a launcher. Invoke the launcher with a task to start it.

    Coroutine frames are allocated from `mr`.

    The completion handler `h1` is called with the task's result on
    success. If `h1` is also invocable with `std::exception_ptr`, it
    handles exceptions too. Otherwise, an unhandled exception calls
    `std::terminate`.

    If the task is abandoned before it completes, as a context's
    teardown does, no completion handler is called. The handlers are
    destroyed with it.

    `H1` must be nothrow move constructible; this is checked at
    compile time. A completion handler that throws calls
    `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @pre `mr` is not null and outlives the launched operation
    (the returned wrapper, start state, and every task started through
    it) until completion or abandonment finishes.

    @par Thread Safety
    The wrapper itself should only be used from one thread. The
    completion handlers may be invoked from any thread where the
    executor schedules work.

    @param ex The executor to execute the task on.
    @param mr The memory resource for frame allocation.
    @param h1 The completion handler for the result and, optionally,
        the exception.

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex, class H1>
[[nodiscard]] auto
run_async(Ex ex, std::pmr::memory_resource* mr, H1 h1)
{
    return run_async_wrapper<Ex, detail::handler_pair<H1, detail::default_handler>, std::pmr::memory_resource*>(
        std::move(ex),
        std::stop_token{},
        detail::handler_pair<H1, detail::default_handler>{std::move(h1)},
        mr);
}

/** Bind an executor, a memory resource, and separate result and error handlers to produce a launcher. Invoke the launcher with a task to start it.

    Coroutine frames are allocated from `mr`.

    The completion handler `h1` is called with the task's result on
    success, and `h2` is called with the `std::exception_ptr` on
    failure.

    If the task is abandoned before it completes, as a context's
    teardown does, no completion handler is called. The handlers are
    destroyed with it.

    `H1` and `H2` must be nothrow move constructible; this is checked at
    compile time. A completion handler that throws calls
    `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @pre `mr` is not null and outlives the launched operation
    (the returned wrapper, start state, and every task started through
    it) until completion or abandonment finishes.

    @par Thread Safety
    The wrapper itself should only be used from one thread. The
    completion handlers may be invoked from any thread where the
    executor schedules work.

    @param ex The executor to execute the task on.
    @param mr The memory resource for frame allocation.
    @param h1 The completion handler to invoke with the result on success.
    @param h2 The completion handler to invoke with the exception on failure.

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex, class H1, class H2>
[[nodiscard]] auto
run_async(Ex ex, std::pmr::memory_resource* mr, H1 h1, H2 h2)
{
    return run_async_wrapper<Ex, detail::handler_pair<H1, H2>, std::pmr::memory_resource*>(
        std::move(ex),
        std::stop_token{},
        detail::handler_pair<H1, H2>{std::move(h1), std::move(h2)},
        mr);
}

// Ex + stop_token + memory_resource*

/** Bind an executor, a stop token, and a memory resource to produce a launcher. Invoke the launcher with a task to start it.

    The stop token is propagated to the task for cooperative
    cancellation.

    Coroutine frames are allocated from `mr`.

    With no completion handlers, the result is discarded and an
    unhandled exception calls `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @pre `mr` is not null and outlives the launched operation
    (the returned wrapper, start state, and every task started through
    it) until completion or abandonment finishes.

    @par Thread Safety
    The wrapper itself should only be used from one thread.

    @param ex The executor to execute the task on.
    @param st The stop token for cooperative cancellation.
    @param mr The memory resource for frame allocation.

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex>
[[nodiscard]] auto
run_async(Ex ex, std::stop_token st, std::pmr::memory_resource* mr)
{
    return run_async_wrapper<Ex, detail::default_handler, std::pmr::memory_resource*>(
        std::move(ex),
        std::move(st),
        detail::default_handler{},
        mr);
}

/** Bind an executor, a stop token, a memory resource, and a result handler to produce a launcher. Invoke the launcher with a task to start it.

    The stop token is propagated to the task for cooperative
    cancellation.

    Coroutine frames are allocated from `mr`.

    The completion handler `h1` is called with the task's result on
    success. If `h1` is also invocable with `std::exception_ptr`, it
    handles exceptions too. Otherwise, an unhandled exception calls
    `std::terminate`.

    If the task is abandoned before it completes, as a context's
    teardown does, no completion handler is called. The handlers are
    destroyed with it.

    `H1` must be nothrow move constructible; this is checked at
    compile time. A completion handler that throws calls
    `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @pre `mr` is not null and outlives the launched operation
    (the returned wrapper, start state, and every task started through
    it) until completion or abandonment finishes.

    @par Thread Safety
    The wrapper itself should only be used from one thread. The
    completion handlers may be invoked from any thread where the
    executor schedules work.

    @param ex The executor to execute the task on.
    @param st The stop token for cooperative cancellation.
    @param mr The memory resource for frame allocation.
    @param h1 The completion handler for the result and, optionally,
        the exception.

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex, class H1>
[[nodiscard]] auto
run_async(Ex ex, std::stop_token st, std::pmr::memory_resource* mr, H1 h1)
{
    return run_async_wrapper<Ex, detail::handler_pair<H1, detail::default_handler>, std::pmr::memory_resource*>(
        std::move(ex),
        std::move(st),
        detail::handler_pair<H1, detail::default_handler>{std::move(h1)},
        mr);
}

/** Bind an executor, a stop token, a memory resource, and separate result and error handlers to produce a launcher. Invoke the launcher with a task to start it.

    The stop token is propagated to the task for cooperative
    cancellation.

    Coroutine frames are allocated from `mr`.

    The completion handler `h1` is called with the task's result on
    success, and `h2` is called with the `std::exception_ptr` on
    failure.

    If the task is abandoned before it completes, as a context's
    teardown does, no completion handler is called. The handlers are
    destroyed with it.

    `H1` and `H2` must be nothrow move constructible; this is checked at
    compile time. A completion handler that throws calls
    `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @pre `mr` is not null and outlives the launched operation
    (the returned wrapper, start state, and every task started through
    it) until completion or abandonment finishes.

    @par Thread Safety
    The wrapper itself should only be used from one thread. The
    completion handlers may be invoked from any thread where the
    executor schedules work.

    @param ex The executor to execute the task on.
    @param st The stop token for cooperative cancellation.
    @param mr The memory resource for frame allocation.
    @param h1 The completion handler to invoke with the result on success.
    @param h2 The completion handler to invoke with the exception on failure.

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex, class H1, class H2>
[[nodiscard]] auto
run_async(Ex ex, std::stop_token st, std::pmr::memory_resource* mr, H1 h1, H2 h2)
{
    return run_async_wrapper<Ex, detail::handler_pair<H1, H2>, std::pmr::memory_resource*>(
        std::move(ex),
        std::move(st),
        detail::handler_pair<H1, H2>{std::move(h1), std::move(h2)},
        mr);
}

// Ex + standard Allocator (value type)

/** Bind an executor and an allocator to produce a launcher. Invoke the launcher with a task to start it.

    Coroutine frames are allocated from a copy of `alloc`, which is
    kept alive until every frame allocated from it is freed.

    With no completion handlers, the result is discarded and an
    unhandled exception calls `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @par Thread Safety
    The wrapper itself should only be used from one thread.

    @param ex The executor to execute the task on.
    @param alloc The allocator for frame allocation (copied and stored).

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex, detail::Allocator Alloc>
[[nodiscard]] auto
run_async(Ex ex, Alloc alloc)
{
    return run_async_wrapper<Ex, detail::default_handler, Alloc>(
        std::move(ex),
        std::stop_token{},
        detail::default_handler{},
        std::move(alloc));
}

/** Bind an executor, an allocator, and a result handler to produce a launcher. Invoke the launcher with a task to start it.

    Coroutine frames are allocated from a copy of `alloc`, which is
    kept alive until every frame allocated from it is freed.

    The completion handler `h1` is called with the task's result on
    success. If `h1` is also invocable with `std::exception_ptr`, it
    handles exceptions too. Otherwise, an unhandled exception calls
    `std::terminate`.

    If the task is abandoned before it completes, as a context's
    teardown does, no completion handler is called. The handlers are
    destroyed with it.

    `H1` must be nothrow move constructible; this is checked at
    compile time. A completion handler that throws calls
    `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @par Thread Safety
    The wrapper itself should only be used from one thread. The
    completion handlers may be invoked from any thread where the
    executor schedules work.

    @param ex The executor to execute the task on.
    @param alloc The allocator for frame allocation (copied and stored).
    @param h1 The completion handler for the result and, optionally,
        the exception.

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex, detail::Allocator Alloc, class H1>
[[nodiscard]] auto
run_async(Ex ex, Alloc alloc, H1 h1)
{
    return run_async_wrapper<Ex, detail::handler_pair<H1, detail::default_handler>, Alloc>(
        std::move(ex),
        std::stop_token{},
        detail::handler_pair<H1, detail::default_handler>{std::move(h1)},
        std::move(alloc));
}

/** Bind an executor, an allocator, and separate result and error handlers to produce a launcher. Invoke the launcher with a task to start it.

    Coroutine frames are allocated from a copy of `alloc`, which is
    kept alive until every frame allocated from it is freed.

    The completion handler `h1` is called with the task's result on
    success, and `h2` is called with the `std::exception_ptr` on
    failure.

    If the task is abandoned before it completes, as a context's
    teardown does, no completion handler is called. The handlers are
    destroyed with it.

    `H1` and `H2` must be nothrow move constructible; this is checked at
    compile time. A completion handler that throws calls
    `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @par Thread Safety
    The wrapper itself should only be used from one thread. The
    completion handlers may be invoked from any thread where the
    executor schedules work.

    @param ex The executor to execute the task on.
    @param alloc The allocator for frame allocation (copied and stored).
    @param h1 The completion handler to invoke with the result on success.
    @param h2 The completion handler to invoke with the exception on failure.

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex, detail::Allocator Alloc, class H1, class H2>
[[nodiscard]] auto
run_async(Ex ex, Alloc alloc, H1 h1, H2 h2)
{
    return run_async_wrapper<Ex, detail::handler_pair<H1, H2>, Alloc>(
        std::move(ex),
        std::stop_token{},
        detail::handler_pair<H1, H2>{std::move(h1), std::move(h2)},
        std::move(alloc));
}

// Ex + stop_token + standard Allocator

/** Bind an executor, a stop token, and an allocator to produce a launcher. Invoke the launcher with a task to start it.

    The stop token is propagated to the task for cooperative
    cancellation.

    Coroutine frames are allocated from a copy of `alloc`, which is
    kept alive until every frame allocated from it is freed.

    With no completion handlers, the result is discarded and an
    unhandled exception calls `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @par Thread Safety
    The wrapper itself should only be used from one thread.

    @param ex The executor to execute the task on.
    @param st The stop token for cooperative cancellation.
    @param alloc The allocator for frame allocation (copied and stored).

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex, detail::Allocator Alloc>
[[nodiscard]] auto
run_async(Ex ex, std::stop_token st, Alloc alloc)
{
    return run_async_wrapper<Ex, detail::default_handler, Alloc>(
        std::move(ex),
        std::move(st),
        detail::default_handler{},
        std::move(alloc));
}

/** Bind an executor, a stop token, an allocator, and a result handler to produce a launcher. Invoke the launcher with a task to start it.

    The stop token is propagated to the task for cooperative
    cancellation.

    Coroutine frames are allocated from a copy of `alloc`, which is
    kept alive until every frame allocated from it is freed.

    The completion handler `h1` is called with the task's result on
    success. If `h1` is also invocable with `std::exception_ptr`, it
    handles exceptions too. Otherwise, an unhandled exception calls
    `std::terminate`.

    If the task is abandoned before it completes, as a context's
    teardown does, no completion handler is called. The handlers are
    destroyed with it.

    `H1` must be nothrow move constructible; this is checked at
    compile time. A completion handler that throws calls
    `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @par Thread Safety
    The wrapper itself should only be used from one thread. The
    completion handlers may be invoked from any thread where the
    executor schedules work.

    @param ex The executor to execute the task on.
    @param st The stop token for cooperative cancellation.
    @param alloc The allocator for frame allocation (copied and stored).
    @param h1 The completion handler for the result and, optionally,
        the exception.

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex, detail::Allocator Alloc, class H1>
[[nodiscard]] auto
run_async(Ex ex, std::stop_token st, Alloc alloc, H1 h1)
{
    return run_async_wrapper<Ex, detail::handler_pair<H1, detail::default_handler>, Alloc>(
        std::move(ex),
        std::move(st),
        detail::handler_pair<H1, detail::default_handler>{std::move(h1)},
        std::move(alloc));
}

/** Bind an executor, a stop token, an allocator, and separate result and error handlers to produce a launcher. Invoke the launcher with a task to start it.

    The stop token is propagated to the task for cooperative
    cancellation.

    Coroutine frames are allocated from a copy of `alloc`, which is
    kept alive until every frame allocated from it is freed.

    The completion handler `h1` is called with the task's result on
    success, and `h2` is called with the `std::exception_ptr` on
    failure.

    If the task is abandoned before it completes, as a context's
    teardown does, no completion handler is called. The handlers are
    destroyed with it.

    `H1` and `H2` must be nothrow move constructible; this is checked at
    compile time. A completion handler that throws calls
    `std::terminate`.

    Construct the task as the direct argument of the two-call expression
    `run_async(ex)(task)`.

    @par Thread Safety
    The wrapper itself should only be used from one thread. The
    completion handlers may be invoked from any thread where the
    executor schedules work.

    @param ex The executor to execute the task on.
    @param st The stop token for cooperative cancellation.
    @param alloc The allocator for frame allocation (copied and stored).
    @param h1 The completion handler to invoke with the result on success.
    @param h2 The completion handler to invoke with the exception on failure.

    @return A wrapper that accepts a `task<T>` for immediate execution.

    @see @ref task
    @see @ref Executor
    @see @ref run_async_wrapper
*/
template<Executor Ex, detail::Allocator Alloc, class H1, class H2>
[[nodiscard]] auto
run_async(Ex ex, std::stop_token st, Alloc alloc, H1 h1, H2 h2)
{
    return run_async_wrapper<Ex, detail::handler_pair<H1, H2>, Alloc>(
        std::move(ex),
        std::move(st),
        detail::handler_pair<H1, H2>{std::move(h1), std::move(h2)},
        std::move(alloc));
}

} // namespace capy
} // namespace boost

#endif
