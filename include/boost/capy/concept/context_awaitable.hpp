//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_CONCEPT_CONTEXT_AWAITABLE_HPP
#define BOOST_CAPY_CONCEPT_CONTEXT_AWAITABLE_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <concepts>
#include <coroutine>
#include <ranges>
#include <type_traits>

namespace boost {
namespace capy {

/** Requires a valid `await_suspend` return type.

    In a `co_await` expression the language accepts exactly three
    return types from `await_suspend`: `void`, `bool`, and
    `std::coroutine_handle<P>` for any promise type `P`. This concept
    expresses that rule so that @ref ContextAwaitable can reject a malformed
    awaitable at constraint-checking time rather than deep inside the
    coroutine machinery.

    See the description of `await_suspend` in @ref ContextAwaitable for the
    meaning attached to each return type.

    @tparam T The return type of `await_suspend`.

    @see @ref ContextAwaitable
*/
template<typename T>
concept AwaitSuspendResult =
    std::same_as<T, void> ||
    std::same_as<T, bool> ||
    std::same_as<T, std::coroutine_handle<>> ||
    requires(T h)
    {
        requires std::same_as<T, std::coroutine_handle<
            std::remove_reference_t<decltype(h.promise())>>>;
    };

/** Requires an awaitable whose `await_suspend` takes the execution environment.

    A type satisfies `ContextAwaitable` when the following hold:

    @li `A` is a move-constructible object type.
    @li `a.await_ready()` returns exactly `bool`.
    @li `a.await_suspend(h, env)` returns a type satisfying
        @ref AwaitSuspendResult.
    @li `a.await_resume()` is well-formed.

    @par `await_ready`

    In the context of processing a `co_await` expression, says
    if the expression can be computed synchronously, without engaging
    the further awaiting machinery.

    _Returns_: exactly `bool`.

    @li `true` when the operation can be computed synchronously via
        immediately calling `await_resume`,
    @li `false` when `await_suspend` needs to be called.

    @par `await_suspend`

    In the context of processing a `co_await` expression, instructs the
    coroutine machinery which coroutine needs to be started or resumed.

    _Preconditions_: `a.await_ready() == false`.

    _Parameters_:

    @li `h`: the handle to the just suspended coroutine,
    @li `env`: the execution environment of the just suspended coroutine.

    _Effects_: If this operation resumes a coroutine, it passes `env` to
    that coroutine's promise. How it does so is specific to `A`.

    _Returns_: The signature has one of these return types: `void`,
    `bool` and `std::coroutine_handle<P>` for any type `P`.

    With a `void` return type, control returns to the resumer of the
    awaiting coroutine. The awaitable takes ownership of scheduling the
    resumption of `h`, for example by posting `env->park(h)` via
    `env->executor.post` or from an asynchronous completion callback.
    (Use a `std::coroutine_handle<>` return type when delegating to
    `env->executor.dispatch` for symmetric transfer.)

    If the return type is `bool`:

    @li value `true` indicates the behavior equivalent to that of the
        `void` return type;

    @li value `false` instructs the coroutine machinery to resume the
        coroutine represented by `h` and to immediately invoke
        `await_resume`.

    If the return type is `std::coroutine_handle<P>`, the compiler
    resumes the coroutine represented by the returned handle. It does so
    in a tail call manner, without consuming the stack.

    _Note_:

    @li Returning `h` is equivalent to returning `false` in the `bool`
        return type signature.
    @li Returning `std::noop_coroutine()` is equivalent to using the
        `void` return type, or to returning `true` in the `bool` return
        type signature.

    _Teardown_: An awaitable that holds the coroutine for later, rather than
    resuming it before returning, parks it via `env->park(h)` and keeps the
    returned @ref coro_chain. If the awaitable, or whatever holds the
    coroutine for it, is torn down before resuming, destroying or resetting
    that @ref coro_chain unwinds the chain from its root.

    _Lifetime_: The object of type @ref await_context pointed to by `env`
    remains valid for the duration of the async operation represented by
    `A`. This guarantee is maintained by @ref run, @ref run_async, and the
    other functions that start a task.

    @par `await_resume`

    Returns the result of the `co_await` expression, if any. It runs when
    the coroutine resumes, or at once when `await_ready` returns `true`.

    If it throws an exception, the exception is propagated out of the
    `co_await` expression into the awaiting coroutine's scope.

    _Returns_: value intended to be returned from the `co_await`
    expression. The return type determines the type of the enclosing
    `co_await` expression and can be `void`.

    @par Example

    The example demonstrates a "leaf" awaitable: one that is associated
    directly with a system's I/O operation but no coroutine.

    @par !example example

    @par Models

    General-purpose class templates that model `ContextAwaitable`:
    @ref task, @ref immediate.

    @tparam A The awaitable type.

    @see @ref AwaitSuspendResult, @ref ContextRunnable, @ref await_context, @ref executor_ref
*/
template<typename A>
concept ContextAwaitable =
    std::is_object_v<A> &&
    std::move_constructible<A> &&
    requires(
        A a,
        std::coroutine_handle<> h,
        await_context const* env)
    {
        { a.await_ready() } -> std::same_as<bool>;
        { a.await_suspend(h, env) } -> AwaitSuspendResult;
        a.await_resume();
    };

/** Names the result type of `A::await_resume()`.

    Given an awaitable `A`, yields the type returned by
    `A::await_resume()`, ignoring any `operator co_await` or
    `await_transform`.

    @tparam A The awaitable type.
*/
template<typename A>
using awaitable_result_t = decltype(std::declval<std::decay_t<A>&>().await_resume());

/** Requires a sized input range whose value type satisfies `ContextAwaitable`.

    A range satisfies `ContextAwaitableRange` if it is a sized input range
    whose value type satisfies @ref ContextAwaitable and can be constructed
    from the range's rvalue reference type.

    @tparam R The range type.
*/
template<typename R>
concept ContextAwaitableRange =
    std::ranges::input_range<R> &&
    std::ranges::sized_range<R> &&
    ContextAwaitable<std::ranges::range_value_t<R>> &&
    std::constructible_from<
        std::ranges::range_value_t<R>,
        std::ranges::range_rvalue_reference_t<R>>;

} // namespace capy
} // namespace boost

#endif
