//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_TASK_HPP
#define BOOST_CAPY_TASK_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/concept/context_awaitable.hpp>
#include <boost/capy/ex/context_awaitable_promise_base.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/detail/context_awaiter.hpp>
#include <boost/capy/ex/frame_allocator.hpp>
#include <boost/capy/results.hpp>

#include <concepts>
#include <coroutine>
#include <cstdint>
#include <exception>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

namespace boost {
namespace capy {

namespace detail {

// Helper base for result storage and return_void/return_value
template<typename T>
struct task_return_base
{
    std::optional<T> result_;

    template<typename U = T>
        requires std::convertible_to<U, T> && std::constructible_from<T, U>
    void return_value(U&& value) noexcept(std::is_nothrow_constructible_v<T, U>)
    {
        result_.emplace(std::forward<U>(value));
    }

    T&& result() noexcept
    {
        BOOST_CAPY_ASSERT(result_.has_value());
        return std::move(*result_);
    }
};

template<>
struct task_return_base<void>
{
    void return_void() noexcept
    {
    }
};

} // namespace detail

/** Defers a coroutine body until awaited, then runs it inline on the caller's thread.

    Use `task<T>` as the return type for coroutines that perform I/O
    and return a value of type `T`. The coroutine body does not start
    executing until the task is awaited, enabling efficient composition
    without unnecessary eager execution.

    The task participates in the I/O awaitable protocol: when awaited,
    it receives the caller's executor, stop token, and frame allocator,
    propagating them to nested `co_await` expressions. This enables
    cancellation and proper completion dispatch across executor
    boundaries.

    @par Effects when awaited

    Let `t` be a `task<T>`. Because `task` is move-only, await it as an
    rvalue (`co_await std::move(t)` or `co_await make_task()`). The
    await moves the coroutine frame into the temporary awaiter and
    suspends the caller. It then transfers control into the task body
    on the current thread without posting to an executor. The task
    records the caller's environment (executor, stop token, and frame
    allocator) by pointer rather than copying it. It propagates that
    environment to every `co_await` inside the body.

    The body runs until it returns or exits via an exception. Control
    then transfers directly back to the awaiting coroutine, again
    without an executor operation.

    `task` never inspects the stop token; it only propagates it. A task
    body observes a stop request through the results of the operations it
    awaits, or by reading the token itself.

    @par Result when awaited
    The value the body passed to `co_return`, moved out of the task, or
    nothing when `T` is `void`.

    If the body exits via an unhandled exception, that exception is
    rethrown instead.

    @par Postconditions when awaited
    The task's coroutine has run to completion and its frame is
    destroyed when the `co_await` full-expression ends. The moved-from
    `task` object is left empty and must not be awaited again.

    @par Thread Safety
    Distinct objects: Safe.
    Shared objects: Unsafe.

    @note Tearing down a suspended coroutine chain (through
    @ref coro_chain abandonment or execution-context shutdown) destroys
    each child frame from the destructor of the parent frame awaiting
    it. Unwinding recurses on the call stack once per nested `task`, so
    the maximum nesting depth of any chain that may be torn down must
    fit the thread's stack.

    @par Example

    @par !example example


    @tparam T The result type. Must be `void` or a cv-unqualified
    object type. Use `task<>` for `task<void>`.

    @see @ref ContextRunnable, @ref ContextAwaitable, @ref run, @ref run_async
*/
template<typename T = void>
struct [[nodiscard]] BOOST_CAPY_CORO_AWAIT_ELIDABLE
    task
{
    static_assert(
        (!std::is_const_v<T> && !std::is_volatile_v<T>) &&
        (std::is_void_v<T> || std::is_object_v<T>),
        "task<T> requires void or a cv-unqualified object type");
    /** Stores `task<T>`'s result and joins the I/O awaitable protocol via `context_awaitable_promise_base`.

        This is the promise object the compiler associates with a
        `task<T>` coroutine. It satisfies the coroutine promise
        requirements and participates in the I/O awaitable protocol via
        @ref context_awaitable_promise_base. It is part of the coroutine
        machinery and is not intended to be used directly by callers.

        It stores the task's result and provides `return_value`, or
        `return_void` for `task<void>`.

        @see @ref context_awaitable_promise_base, @ref ContextRunnable
    */
    struct promise_type
        : context_awaitable_promise_base<promise_type>
        , detail::task_return_base<T>
    {
    private:
        friend task;
        union { std::exception_ptr ep_; };
        bool has_ep_;

    public:
        /// Construct the promise with no stored exception.
        promise_type() noexcept
            : has_ep_(false)
        {
        }

        /// Destroy the promise, releasing any stored exception.
        ~promise_type()
        {
            if(has_ep_)
                ep_.~exception_ptr();
        }

        /** Return the exception captured by the coroutine body, if any.

            @return The stored exception, or a null `std::exception_ptr`
            if the coroutine did not exit via an unhandled exception.
        */
        std::exception_ptr exception() const noexcept
        {
            if(has_ep_)
                return ep_;
            return {};
        }

        /** Return the owning `task` for this coroutine.

            Called by the compiler to produce the object returned to the
            caller when the coroutine is created.

            @return A `task` owning the coroutine frame.
        */
        task get_return_object() noexcept
        {
            return task{std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        /** Return the initial-suspend awaiter.

            The coroutine always suspends at the initial suspend point,
            so the body does not start until the task is awaited. When the
            body is resumed, the awaiter restores the thread-local frame
            allocator from the stored environment.

            @return An awaiter that suspends unconditionally.
        */
        auto initial_suspend() noexcept
        {
            struct awaiter
            {
                promise_type* p_;

                bool await_ready() const noexcept
                {
                    return false;
                }

                void await_suspend(std::coroutine_handle<>) const noexcept
                {
                }

                void await_resume() const noexcept
                {
                    // Restore TLS when body starts executing
                    set_current_frame_allocator(p_->environment()->frame_allocator);
                }
            };
            return awaiter{this};
        }

        /** Return the final-suspend awaiter.

            The coroutine always suspends at the final suspend point. The
            awaiter's `await_suspend` performs symmetric transfer to the
            stored continuation (consuming it), resuming the awaiting
            coroutine.

            @return An awaiter that suspends and transfers to the
            continuation.
        */
        auto final_suspend() noexcept
        {
            struct awaiter
            {
                promise_type* p_;

                bool await_ready() const noexcept
                {
                    return false;
                }

                std::coroutine_handle<> await_suspend(std::coroutine_handle<>) const noexcept
                {
                    return p_->continuation();
                }

                void await_resume() const noexcept {} // LCOV_EXCL_LINE final_suspend awaiter, never resumed
            };
            return awaiter{this};
        }

        /** Capture the in-flight exception from the coroutine body.

            Called by the compiler when the coroutine body exits via an
            unhandled exception. The captured exception is rethrown when
            the task is awaited.
        */
        void unhandled_exception() noexcept
        {
            ::new (static_cast<void*>(&ep_)) std::exception_ptr(
                std::current_exception());
            has_ep_ = true;
        }

        /** Transform a nested awaitable before `co_await`.

            Wraps a @ref ContextAwaitable in an awaiter so the
            coroutine's environment is propagated into it. A diagnostic
            is emitted if the awaitable does not satisfy @ref ContextAwaitable.

            @param a The awaitable expression from `co_await a`.

            @return The wrapped awaitable.
        */
        template<class Awaitable>
        auto transform_awaitable(Awaitable&& a)
        {
            using A = std::decay_t<Awaitable>;
            if constexpr (ContextAwaitable<A>)
            {
                return detail::context_awaiter<A, promise_type>{
                    std::forward<Awaitable>(a), this};
            }
            else
            {
                static_assert(ContextAwaitable<A>, "requires ContextAwaitable");
            }
        }
    };

    /** Destroy the task and its coroutine frame if owned.

        @pre The frame is not lent: no parent is suspended awaiting
        it, unless its chain is being unwound after @ref coro_chain::reset.
        Destroying a lent frame otherwise calls `std::terminate`; end
        a running chain by requesting stop, or by destroying its
        execution context.

        @note Destroying a suspended frame destroys its live locals,
        including any awaiter owning a child `task`, recursing on the
        call stack once per nested level.
    */
    ~task()
    {
        destroy_frame();
    }

    /** Check whether the awaited task is already complete.

        Always returns `false`; a task is lazy and has not started when
        it is awaited, so the awaiting coroutine always suspends.

        @return `false`.
    */
    bool await_ready() const noexcept
    {
        return false;
    }

    /** Return the task's result, rethrowing any captured exception.

        If the coroutine body exited via an unhandled exception, that
        exception is rethrown here. Otherwise the result is returned by
        move.

        @pre `handle()` is non-null and the coroutine has completed.

        @throws The exception captured by the coroutine body, if any.

        @note Discarding a `results` silently drops the error
        code, so this overload is marked `[[nodiscard]]`.

        @return The `results` value produced by the coroutine body.
    */
    [[nodiscard]] auto await_resume()
        requires detail::is_results_v<T>
    {
        auto h = handle();
        BOOST_CAPY_ASSERT(h);
        clear_lent();
        if(h.promise().has_ep_)
            std::rethrow_exception(h.promise().ep_);
        BOOST_CAPY_ASSERT(h.promise().result_.has_value());
        return std::move(*h.promise().result_);
    }

    /** Return the task's result, rethrowing any captured exception.

        If the coroutine body exited via an unhandled exception, that
        exception is rethrown here. Otherwise the result is returned by
        move for non-void `T`, and nothing is returned for `task<void>`.

        @pre `handle()` is non-null and the coroutine has completed.

        @throws The exception captured by the coroutine body, if any.

        @return The result value for non-void `T`; otherwise `void`.
    */
    auto await_resume()
        requires (! detail::is_results_v<T>)
    {
        auto h = handle();
        BOOST_CAPY_ASSERT(h);
        clear_lent();
        if(h.promise().has_ep_)
            std::rethrow_exception(h.promise().ep_);
        if constexpr (! std::is_void_v<T>)
        {
            BOOST_CAPY_ASSERT(h.promise().result_.has_value());
            return std::move(*h.promise().result_);
        }
        else
            return;
    }

    /** Start the task with the awaiting coroutine's context.

        Stores `cont` as the continuation to resume on completion.
        Stores `env` as the execution environment propagated to nested
        `co_await` expressions, marks the frame as lent, and transfers
        control into the task's coroutine body via the returned handle.
        This function does not throw.

        @pre `handle()` is non-null and `!handle().done()`.
        @pre `env` is non-null and outlives the task.

        @param cont The awaiting coroutine to resume when the task
        completes.

        @param env The execution environment (executor, stop token, and
        frame allocator). It must outlive the task.

        @return The task's coroutine handle, for symmetric transfer.
    */
    std::coroutine_handle<> await_suspend(
        std::coroutine_handle<> cont,
        await_context const* env) noexcept
    {
        auto h = handle();
        BOOST_CAPY_ASSERT(h && !h.done());
        h.promise().set_continuation(cont);
        h.promise().set_environment(env);
        mark_lent(h);
        return h;
    }

    /** Return the coroutine handle.

        @note Do not call `destroy()` on the returned handle while the
        task is being awaited. The awaiting frame still holds the
        handle and destroys it again, which has undefined behavior.
        The operation, queue or primitive holding a suspended coroutine
        gives it up by resetting or destroying its @ref coro_chain.
        The task's lifetime is normally managed by `run_async`, `run`,
        or the awaiting parent. For cooperative cancellation, use
        `std::stop_token`.

        @return The coroutine handle, or a null handle if the task is empty.
    */
    std::coroutine_handle<promise_type> handle() const noexcept
    {
#if BOOST_CAPY_TASK_TAGGED_LENT
        return std::coroutine_handle<promise_type>::from_address(
            reinterpret_cast<void*>(h_ & ~std::uintptr_t(1)));
#else
        return h_;
#endif
    }

    /** Release ownership of the coroutine frame.

        After calling this, destroying the task does not destroy the
        coroutine frame. The caller becomes responsible for the frame's
        lifetime.

        @par Postconditions
        `handle()` returns a null handle. Callers needing the
        original handle must save it, via @ref handle, before
        calling this.

        @note The caller may call `destroy()` on the released handle
        only when the task has not started or has fully completed.
        Destroying the released handle of a task that is being
        awaited is not supported and has undefined behavior.
    */
    void release() noexcept
    {
#if BOOST_CAPY_TASK_TAGGED_LENT
        h_ = 0;
#else
        h_ = nullptr;
#endif
    }

    /** Copy construction is disabled; a task uniquely owns its frame.

        @param other The task that would be copied.
    */
    task(task const& other) = delete;

    /** Copy assignment is disabled; a task uniquely owns its frame.

        @param other The task that would be assigned from.

        @return A reference to `*this`.
    */
    task& operator=(task const& other) = delete;

    /** Construct by moving, transferring ownership of the frame.

        @pre `other` is not being awaited. Moving from a task whose
        frame is lent has undefined behavior.

        @par Postconditions
        `other` is empty and must not be awaited.

        @param other The task to move from.
    */
    task(task&& other) noexcept
#if BOOST_CAPY_TASK_TAGGED_LENT
        : h_(std::exchange(other.h_, 0))
#else
        : h_(std::exchange(other.h_, nullptr))
#endif
    {
    }

    /** Assign by moving, transferring ownership of the frame.

        If this task already owns a coroutine frame, that frame is
        destroyed first. Self-assignment is a no-op.

        @pre The frame being replaced is not lent: no parent is
        suspended awaiting it, unless its chain is being unwound after
        @ref coro_chain::reset. Replacing a lent frame otherwise calls
        `std::terminate`.

        @pre `other` is not being awaited. Moving from a task whose
        frame is lent has undefined behavior.

        @par Postconditions
        `other` is empty and must not be awaited.

        @param other The task to move from.

        @return A reference to `*this`.
    */
    task& operator=(task&& other) noexcept
    {
        if(this != &other)
        {
#if BOOST_CAPY_TASK_TAGGED_LENT
            auto const next = std::exchange(other.h_, 0);
#else
            auto const next = std::exchange(other.h_, nullptr);
#endif
            destroy_frame();
            h_ = next;
        }
        return *this;
    }

private:
#if BOOST_CAPY_TASK_TAGGED_LENT
    // Bit 0 encodes whether this frame is currently lent to an awaiting caller.
    std::uintptr_t h_ = 0;

    explicit task(std::coroutine_handle<promise_type> h) noexcept
        : h_(reinterpret_cast<std::uintptr_t>(h.address()))
    {
        BOOST_CAPY_ASSERT((h_ & std::uintptr_t(1)) == 0);
    }

    void mark_lent(std::coroutine_handle<promise_type>) noexcept
    {
        h_ |= std::uintptr_t(1);
    }

    void clear_lent() noexcept
    {
        h_ &= ~std::uintptr_t(1);
    }

    void destroy_frame() noexcept
    {
        auto const raw = std::exchange(h_, 0);
        if(!raw)
            return;
        auto const h = std::coroutine_handle<promise_type>::from_address(
            reinterpret_cast<void*>(raw & ~std::uintptr_t(1)));
        if(raw & std::uintptr_t(1)) [[unlikely]]
            promise_type::destroy_coro_lent(h);
        else
            h.destroy();
    }
#else
    std::coroutine_handle<promise_type> h_;

    explicit task(std::coroutine_handle<promise_type> h) noexcept
        : h_(h)
    {
    }

    void mark_lent(std::coroutine_handle<promise_type> h) noexcept
    {
        h.promise().set_lent(true);
    }

    void clear_lent() noexcept
    {
        h_.promise().set_lent(false);
    }

    void destroy_frame() noexcept
    {
        promise_type::destroy_coro(std::exchange(h_, nullptr));
    }
#endif
};

} // namespace capy
} // namespace boost

#endif
