//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_TEST_RUN_BLOCKING_HPP
#define BOOST_CAPY_TEST_RUN_BLOCKING_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/error.hpp>
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/work.hpp>
#if BOOST_CAPY_HAS_COROUTINES
# include <boost/capy/concept/execution_context.hpp>
# include <boost/capy/concept/executor.hpp>
# include <boost/capy/ex/coro_chain.hpp>
# include <boost/capy/ex/frame_allocator.hpp>
# include <boost/capy/ex/recycling_memory_resource.hpp>
# include <boost/capy/ex/run_async.hpp>
# include <coroutine>
# include <stop_token>
#endif

#include <exception>
#include <system_error>
#include <type_traits>
#include <utility>

namespace boost {
namespace capy {
namespace test {

class blocking_context;

/** Dispatches work inline for symmetric transfer, or enqueues it into the owning `blocking_context`.

    This executor is used internally by @ref run_blocking to
    execute coroutine tasks on the calling thread. Work submitted
    via `dispatch()` from within the context's event loop is
    returned for symmetric transfer; from elsewhere it is queued. Work
    submitted via `post()` is enqueued and processed by the
    @ref blocking_context event loop.

    Users do not construct this type directly. It is obtained
    from @ref blocking_context::get_executor.

    @par Thread Safety
    All member functions are safe to call from any thread.

    @see @ref blocking_context, @ref run_blocking
*/
struct BOOST_CAPY_DECL blocking_executor
{
    /** Construct from a context pointer.

        @param ctx The owning execution context.
    */
    explicit blocking_executor(
        blocking_context* ctx) noexcept
        : ctx_(ctx)
    {
    }

    /** Compare two blocking executors for equality.

        Two executors are equal if they share the same context.

        @param other The executor to compare against.

        @return `true` if both executors share the same context.
    */
    bool
    operator==(blocking_executor const& other) const noexcept;

    /** Return the associated execution context.

        @return A reference to the owning `blocking_context`.
    */
    blocking_context&
    context() const noexcept;

    /// Notify the owning context that work has started.
    void on_work_started() const noexcept;

    /// Notify the owning context that work has finished.
    void on_work_finished() const noexcept;

#if BOOST_CAPY_HAS_COROUTINES
    /** Dispatch work, running it inline when already in the loop.

        Called from within the context's event loop, returns the
        leaf handle for the caller to resume by symmetric transfer.
        Called from anywhere else, including while the context is
        shutting down, queues the chain as @ref post does.

        @param c The continuation chain to execute.

        @return `c.release_handle()` for symmetric transfer, or
            `std::noop_coroutine()` if `c` is empty or was queued.
    */
    std::coroutine_handle<>
    dispatch(coro_chain&& c) const
    {
        if(!c)
            return std::noop_coroutine();
        if(running_in_this_thread())
            return c.release_handle();
        post(std::move(c));
        return std::noop_coroutine();
    }
#endif

    /** Post work for deferred execution.

        Enqueues the work item into the context's work
        queue. The item is resumed when the blocking event
        loop processes it.

        @param w The work item to enqueue.
    */
    void
    post(work_item&& w) const;

private:
    bool
    running_in_this_thread() const noexcept;

    blocking_context* ctx_;
};

/** Runs a work queue and event loop on the calling thread until the task completes.

    Provides a work queue and event loop that runs on the
    calling thread. Coroutines dispatched through the
    associated @ref blocking_executor have their `post()`
    calls enqueued and processed by @ref run, which blocks
    until @ref signal_done or @ref signal_abandoned is called.

    This context is created internally by @ref run_blocking.
    Users do not interact with it directly.

    Coroutines still queued when the context is destroyed are
    unwound via @ref work_item::reset rather than resumed.

    @par Thread Safety
    The event loop runs on the thread that calls `run()`.
    `signal_done()`, `signal_abandoned()`, and `enqueue()` are safe
    to call from any thread.

    @see @ref blocking_executor, @ref run_blocking
*/
class BOOST_CAPY_DECL blocking_context
    : public execution_context
{
    struct impl;
    impl* impl_;

public:
    /// Names `blocking_executor` as the type `get_executor()` returns.
    using executor_type = blocking_executor;

    /** Construct a blocking context.

        Allocates the internal work queue and
        synchronization state.
    */
    blocking_context();

    /// Destroy the blocking context.
    ~blocking_context();

    /** Return an executor bound to this context.

        @return A `blocking_executor` that enqueues work
            into this context's queue.
    */
    blocking_executor
    get_executor() noexcept;

    /** Signal that the task has completed.

        Wakes the event loop so that @ref run returns.
    */
    void
    signal_done() noexcept;

    /** Signal that the task has completed with an error.

        Stores the exception and wakes the event loop
        so that @ref run rethrows it.

        @param ep The exception to propagate.
    */
    void
    signal_done(std::exception_ptr ep) noexcept;

    /** Signal that the task was abandoned without a result.

        Wakes the event loop so that @ref run throws
        `std::system_error` with `error::canceled`.
    */
    void
    signal_abandoned() noexcept;

    /** Run the event loop until done.

        Blocks the calling thread, processing posted
        work items until @ref signal_done or
        @ref signal_abandoned is called and all outstanding
        work completes. After draining remaining work, rethrows
        any stored exception or throws `std::system_error` with
        `error::canceled` if abandoned.

        @par Exception Safety
        Basic guarantee. If the completed task stored an
        exception via `signal_done(ep)`, it is rethrown. If
        abandoned without an exception, throws `std::system_error`
        with `error::canceled`.
    */
    void
    run();

    /** Enqueue a work item for processing.

        The moved-in @ref work_item is reset (unwinding any held
        coroutine chain) if the context is destroyed first.

        @param w The work item to enqueue.
    */
    void
    enqueue(work_item&& w);

private:
    friend struct blocking_executor;

    void on_work_started() noexcept;
    void on_work_finished() noexcept;
};

#if BOOST_CAPY_HAS_COROUTINES

/** Forward a task's outcome to its handlers, then signal the blocking context.

    Forwards invocations to the contained handlers, then
    signals the `blocking_context` so that its event loop
    unblocks. Exceptions thrown by the handlers are captured
    and stored for later rethrow.

    @par Thread Safety
    Safe to invoke from any thread.

    @tparam H1 The success handler type.
    @tparam H2 The error handler type.

    @see @ref run_blocking, @ref blocking_context
*/
template<class H1, class H2>
struct blocking_handler_wrapper
{
    /// The context signalled once the handler returns.
    blocking_context* ctx_;

    /// The success and error handlers to forward to.
    detail::handler_pair<H1, H2> handlers_;

    /** Destroy the wrapper.

        A wrapper destroyed without being invoked belongs to an
        abandoned chain, which delivers no result. The context is
        signalled with `error::canceled`, so its loop neither waits
        forever nor reports success.
    */
    ~blocking_handler_wrapper()
    {
        if(ctx_)
            ctx_->signal_abandoned();
    }

    /** Construct from a context and handlers.

        @param ctx The context to signal.

        @param handlers The handlers to forward to.
    */
    blocking_handler_wrapper(
        blocking_context* ctx,
        detail::handler_pair<H1, H2> handlers)
        : ctx_(ctx)
        , handlers_(std::move(handlers))
    {
    }

    /** Construct by moving, leaving `other` unable to signal.

        @param other The wrapper to move from.
    */
    blocking_handler_wrapper(blocking_handler_wrapper&& other) noexcept
        : ctx_(std::exchange(other.ctx_, nullptr))
        , handlers_(std::move(other.handlers_))
    {
    }

    /** Invoke the handler with a non-void result.

        @param v The result value to forward to the handler.
    */
    template<class T>
    void operator()(T&& v)
    {
        try
        {
            handlers_(std::forward<T>(v));
        }
        catch(...)
        {
            std::exchange(ctx_, nullptr)->signal_done(
                std::current_exception());
            return;
        }
        std::exchange(ctx_, nullptr)->signal_done();
    }

    /** Invoke the handler for a void result. */
    void operator()()
    {
        try
        {
            handlers_();
        }
        catch(...)
        {
            std::exchange(ctx_, nullptr)->signal_done(
                std::current_exception());
            return;
        }
        std::exchange(ctx_, nullptr)->signal_done();
    }

    /** Invoke the handler with an exception.

        @param ep The exception to forward to the error handler.
    */
    void operator()(std::exception_ptr ep)
    {
        try
        {
            handlers_(ep);
        }
        catch(...)
        {
            std::exchange(ctx_, nullptr)->signal_done(
                std::current_exception());
            return;
        }
        std::exchange(ctx_, nullptr)->signal_done();
    }
};

/** Starts a `blocking_context`, runs the task on it, and pumps the event loop until it completes.

    Holds the handlers and optional stop token. When invoked
    with a task, creates a @ref blocking_context, starts
    the task via `run_async`, and pumps the event loop until
    the task completes.

    The rvalue ref-qualifier on `operator()` restricts invocation
    to rvalues, so `run_blocking(h)(task)` is the supported spelling.
    `operator()` moves `h1_` out of the wrapper, and `h2_` too unless
    `H2` is `default_handler`. The stop token is copied, not moved.
    The wrapper is single-use regardless. A stored wrapper needs an
    explicit `std::move` to invoke:
    `auto w = run_blocking(h); std::move(w)(task);`. That explicit
    `std::move` surfaces the single-use hazard that a bare `w(task)`
    on an lvalue would otherwise hide.

    @pre `H1` and `H2` are nothrow move constructible.

    @par Thread Safety
    The wrapper itself should only be used from one thread.
    The calling thread blocks until the task completes.

    @par Example
    @code
    task<int> compute();

    int result = 0;
    run_blocking([&](int v) { result = v; })(compute());
    @endcode

    @tparam H1 The success handler type.
    @tparam H2 The error handler type.

    @see @ref run_blocking, @ref run_async
*/
template<class H1, class H2>
class [[nodiscard]] run_blocking_wrapper
{
    std::stop_token st_;
    H1 h1_;
    H2 h2_;
    std::pmr::memory_resource* prev_alloc_;

public:
    /** Construct wrapper with stop token and handlers.

        @param st The stop token for cooperative cancellation.
        @param h1 The success handler.
        @param h2 The error handler.
    */
    run_blocking_wrapper(
        std::stop_token st,
        H1 h1,
        H2 h2)
        : st_(std::move(st))
        , h1_(std::move(h1))
        , h2_(std::move(h2))
        , prev_alloc_(get_current_frame_allocator())
    {
        set_current_frame_allocator(get_recycling_memory_resource());
    }

    ~run_blocking_wrapper()
    {
        set_current_frame_allocator(prev_alloc_);
    }

    /** Copy construction is disabled; the wrapper is single-use.

        @param other The wrapper that would be copied.
    */
    run_blocking_wrapper(run_blocking_wrapper const& other) = delete;

    /** Move construction is disabled; the wrapper is single-use.

        @param other The wrapper that would be moved from.
    */
    run_blocking_wrapper(run_blocking_wrapper&& other) = delete;

    /** Copy assignment is disabled; the wrapper is single-use.

        @param other The wrapper that would be assigned from.

        @return A reference to `*this`.
    */
    run_blocking_wrapper& operator=(run_blocking_wrapper const& other) = delete;

    /** Move assignment is disabled; the wrapper is single-use.

        @param other The wrapper that would be moved from.

        @return A reference to `*this`.
    */
    run_blocking_wrapper& operator=(run_blocking_wrapper&& other) = delete;

    /** Start the task and block until completion.

        Creates a blocking_context with a single-threaded
        event loop, starts the task via `run_async`, then
        pumps the loop until the task completes or throws.

        @throws std::system_error with `error::canceled` if the task
            is abandoned before it completes.

        @throws Any exception the task exits with that no error
            handler consumes, or any exception a handler throws.

        @param t The task to execute.
    */
    template<ContextRunnable Task>
    void
    operator()(Task t) &&
    {
        blocking_context ctx;

        auto make_handlers = [&]() {
            if constexpr(
                std::is_same_v<H2, detail::default_handler>)
                return detail::handler_pair<H1, H2>{
                    std::move(h1_)};
            else
                return detail::handler_pair<H1, H2>{
                    std::move(h1_), std::move(h2_)};
        };

        run_async(
            ctx.get_executor(),
            st_,
            blocking_handler_wrapper<H1, H2>{
                &ctx, make_handlers()}
        )(std::move(t));

        ctx.run();
    }
};

/** Create a wrapper that runs a task to completion and discards its result.

    Invoking the returned wrapper with a task executes it on a
    single-threaded event loop. The call blocks the calling thread
    until the task completes or throws.

    @par Exception Safety
    Basic guarantee. If the task throws, the exception is
    rethrown to the caller.
    If the task is abandoned before it completes, the call throws
    `std::system_error` with `error::canceled`.

    @par Example
    @par !example example_2


    @return A wrapper that accepts a task for blocking execution.

    @see @ref run_async
*/
[[nodiscard]] inline auto
run_blocking()
{
    return run_blocking_wrapper<
        detail::default_handler,
        detail::default_handler>(
            std::stop_token{},
            detail::default_handler{},
            detail::default_handler{});
}

/** Create a wrapper that runs a task to completion and passes its result to a handler.

    Invoking the returned wrapper with a task executes it on a
    single-threaded event loop and blocks until completion. The
    handler `h1` is called with the result on success. If `h1` is
    also invocable with `std::exception_ptr`, it handles exceptions
    too. Otherwise, exceptions are rethrown.

    @pre `H1` is nothrow move constructible.

    @par Exception Safety
    Basic guarantee. Exceptions from the task are passed
    to `h1` if it accepts `std::exception_ptr`, otherwise
    rethrown.
    If the task is abandoned before it completes, the call throws
    `std::system_error` with `error::canceled`.

    @par Example
    @par !example example_3


    @param h1 Handler invoked with the result on success,
        and optionally with `std::exception_ptr` on failure.

    @return A wrapper that accepts a task for blocking execution.

    @see @ref run_async
*/
template<class H1>
    requires (!std::is_convertible_v<H1, std::stop_token>)
[[nodiscard]] auto
run_blocking(H1 h1)
{
    return run_blocking_wrapper<
        H1,
        detail::default_handler>(
            std::stop_token{},
            std::move(h1),
            detail::default_handler{});
}

/** Create a wrapper that runs a task to completion with separate handlers.

    Invoking the returned wrapper with a task executes it on a
    single-threaded event loop and blocks until completion. The
    handler `h1` is called on success, `h2` on failure.

    @pre `H1` and `H2` are nothrow move constructible.

    @par Exception Safety
    Basic guarantee. Exceptions from the task are passed
    to `h2`.
    If the task is abandoned before it completes, the call throws
    `std::system_error` with `error::canceled`.

    @par Example
    @par !example example_1


    @param h1 Handler invoked with the result on success.
    @param h2 Handler invoked with the exception on failure.

    @return A wrapper that accepts a task for blocking execution.

    @see @ref run_async
*/
template<class H1, class H2>
    requires (!std::is_convertible_v<H1, std::stop_token>)
[[nodiscard]] auto
run_blocking(H1 h1, H2 h2)
{
    return run_blocking_wrapper<
        H1,
        H2>(
            std::stop_token{},
            std::move(h1),
            std::move(h2));
}

/** Create a wrapper that runs a task to completion under a stop token.

    Invoking the returned wrapper with a task executes it on a
    single-threaded event loop with the given stop token. The call
    blocks until completion.

    @par Exception Safety
    Basic guarantee. If the task throws, the exception is
    rethrown to the caller.
    If the task is abandoned before it completes, the call throws
    `std::system_error` with `error::canceled`.

    @param st The stop token for cooperative cancellation.

    @return A wrapper that accepts a task for blocking execution.

    @see @ref run_async
*/
[[nodiscard]] inline auto
run_blocking(std::stop_token st)
{
    return run_blocking_wrapper<
        detail::default_handler,
        detail::default_handler>(
            std::move(st),
            detail::default_handler{},
            detail::default_handler{});
}

/** Create a wrapper that runs a task to completion under a stop token, passing its result to a handler.

    Invoking the returned wrapper with a task executes it on a
    single-threaded event loop with the given stop token, and
    blocks until completion. The handler `h1` is called with the
    result on success. If `h1` is also invocable with
    `std::exception_ptr`, it handles exceptions too. Otherwise,
    exceptions are rethrown.

    @pre `H1` is nothrow move constructible.

    @par Exception Safety
    Basic guarantee. Exceptions from the task are passed
    to `h1` if it accepts `std::exception_ptr`, otherwise
    rethrown.
    If the task is abandoned before it completes, the call throws
    `std::system_error` with `error::canceled`.

    @param st The stop token for cooperative cancellation.
    @param h1 Handler invoked with the result on success.

    @return A wrapper that accepts a task for blocking execution.

    @see @ref run_async
*/
template<class H1>
[[nodiscard]] auto
run_blocking(std::stop_token st, H1 h1)
{
    return run_blocking_wrapper<
        H1,
        detail::default_handler>(
            std::move(st),
            std::move(h1),
            detail::default_handler{});
}

/** Create a wrapper that runs a task to completion under a stop token with separate handlers.

    Invoking the returned wrapper with a task executes it on a
    single-threaded event loop with the given stop token, and
    blocks until completion. The handler `h1` is called on
    success, `h2` on failure.

    @pre `H1` and `H2` are nothrow move constructible.

    @par Exception Safety
    Basic guarantee. Exceptions from the task are passed
    to `h2`.
    If the task is abandoned before it completes, the call throws
    `std::system_error` with `error::canceled`.

    @param st The stop token for cooperative cancellation.
    @param h1 Handler invoked with the result on success.
    @param h2 Handler invoked with the exception on failure.

    @return A wrapper that accepts a task for blocking execution.

    @see @ref run_async
*/
template<class H1, class H2>
[[nodiscard]] auto
run_blocking(std::stop_token st, H1 h1, H2 h2)
{
    return run_blocking_wrapper<
        H1,
        H2>(
            std::move(st),
            std::move(h1),
            std::move(h2));
}

#endif // BOOST_CAPY_HAS_COROUTINES

} // namespace test
} // namespace capy
} // namespace boost

#endif
