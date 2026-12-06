//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_CONCEPT_EXECUTOR_HPP
#define BOOST_CAPY_CONCEPT_EXECUTOR_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/ex/coro_chain.hpp>

#include <concepts>
#include <coroutine>
#include <type_traits>
#include <utility>

namespace boost {
namespace capy {

class execution_context;

/** Requires a copyable type to dispatch or post continuations to its context.

    An executor embodies a set of rules for determining how and where
    coroutines are executed. It provides operations to submit work
    and to track outstanding work for graceful shutdown.

    Ordinary users writing coroutine tasks do not interact with
    `dispatch` and `post` directly. These operations are used by
    authors of coroutine machinery: `promise_type` implementations,
    awaitables, and `await_transform`. That code implements asynchronous
    algorithms such as `when_all`, `when_any`, `async_mutex`,
    channels, and similar primitives.

    @par Syntactic Requirements

    @li `E` must be nothrow copy and move constructible.
    @li `ce == ce2` must return a type convertible to `bool`, `noexcept`.
    @li `ce.context()` must return an lvalue reference to a type derived
        from @ref execution_context, `noexcept`.
    @li `ce.on_work_started()` must be valid and `noexcept`.
    @li `ce.on_work_finished()` must be valid and `noexcept`.
    @li `ce.dispatch(std::move(c))` must return `std::coroutine_handle<>`
        for a @ref coro_chain `c`.
    @li `ce.post(std::move(w))` must be valid for a @ref work_item `w`.

    @par Semantic Requirements

    The `context` operation returns the owning context:

    @li Returns a reference to the execution context that created
        this executor.
    @li Members may be called only while the context exists.

    The `on_work_started` and `on_work_finished` operations track work:

    @li Calls must be paired; each `on_work_started` must have a
        matching `on_work_finished`.
    @li The context uses this count to determine when shutdown
        is complete.
    @li These are not intended for direct use by callers. They
        are public so that work guards can invoke them. This
        enables user-defined guards with additional tracking
        behaviors, without the library needing to grant friendship
        to types it cannot anticipate.

    The `dispatch` operation returns a handle for symmetric transfer:

    Every coroutine resumption must go through symmetric transfer
    or the executor's queue. It must never go through an inline
    `resume()` or `dispatch()` that creates a frame below the
    resumed coroutine.

    @li If the executor determines it is safe to resume inline,
        returns `c.release_handle()` for the caller to use in symmetric
        transfer. One such case is an executor already on the correct
        thread.
    @li Otherwise, posts `std::move(c)` for later execution and
        returns `std::noop_coroutine()`.
    @li The caller must use the returned handle appropriately.
        Return it from `await_suspend` for symmetric transfer, or
        call `.resume()` if at the event loop pump level.

    A conforming implementation might look like:

    @par !example example_1


    The `post` operation queues a @ref work_item for later execution:

    @li Never blocks the caller.
    @li The work item executes on the executor's associated context.

    @par Work Item and Chain Ownership

    `dispatch` accepts an rvalue @ref coro_chain, and `post` accepts an
    rvalue @ref work_item (to which `coro_chain&&` binds directly via
    public inheritance). Both take unique ownership when submission
    succeeds. If `dispatch` or `post` throws an exception, it must
    leave the caller's `coro_chain` or `work_item` intact so the caller
    retains ownership.

    When `dispatch` resumes inline, it consumes ownership via
    `c.release_handle()` and returns the raw leaf handle for symmetric
    transfer. When `dispatch` falls through to `post`, ownership is
    transferred into the executor's queue.

    @par Frame Allocator TLS

    The library propagates a frame allocator via thread-local
    storage. When an executor dequeues a @ref work_item holding a
    @ref coro_chain and calls `w.resume()` (or `w()`),
    `chain_state::resume()` (also invoked by `coro_chain::resume()`)
    automatically saves and restores the thread-local frame allocator
    around resuming the leaf coroutine, preventing a resumed coroutine
    from permanently overwriting the worker thread's value.

    @par Executor Validity

    Once `ctx.shutdown()` has begun, the context runs no more work.
    `dispatch` and `post` remain valid until the context is destroyed,
    but never run the work they are given. Instead the executor
    resets or destroys the @ref work_item (or @ref coro_chain), either
    at once or no later than the context's destruction. A context does
    the same with the work items it holds. An executor takes a
    @ref work_item off its queue before it resumes or resets it.
    Resetting inside `post` may unwind a held coroutine chain before
    `post` returns. That reset is therefore the executor's last touch of
    the @ref work_item, and of the executor object, which may live in a
    frame the unwind destroys. A `post` that throws has neither queued
    nor reset the @ref work_item; the caller still holds it. Copy,
    comparison, `context()`, `on_work_started`, and `on_work_finished`
    also remain valid until the context is destroyed. Calling any
    member after the context is destroyed is undefined behavior.

    @par Throwing `post` or `dispatch`

    An exception from `post` or `dispatch` reaches the caller only
    where nothing has started yet: @ref run_async rethrows it after
    destroying the unstarted task. Everywhere else the library calls
    them where an exception cannot propagate, and `std::terminate` is
    called. Those call sites are:

    @li A @ref task suspending. This includes @ref when_all and
        @ref when_any starting their children, and @ref run moving to
        its executor.
    @li @ref work_item::reset posting an unwind for a held coroutine chain.
    @li A join or a @ref run boundary resuming the coroutine awaiting it.
    @li @ref async_mutex, @ref async_event or @ref async_waker resuming
        a waiter. The trigger may be an unlock, a set, a wake, a stop
        request, or the object's own destruction.

    @par Thread Safety
    Distinct objects: Safe.
    Shared objects: Safe for copy, comparison, and `context()`.

    @par Conforming Signatures

    @par !example example_2

    @tparam E The executor type.

    @see @ref ExecutionContext, @ref execution_context, @ref work_item, @ref coro_chain
*/
// tag::executor_concept[]
template<class E>
concept Executor =
    std::is_nothrow_copy_constructible_v<E> &&
    std::is_nothrow_move_constructible_v<E> &&
    requires(E const& ce, E const& ce2, coro_chain c, work_item w) {
        { ce == ce2 } noexcept -> std::convertible_to<bool>;
        { ce.context() } noexcept;
        requires std::is_lvalue_reference_v<decltype(ce.context())> &&
            std::derived_from<
                std::remove_reference_t<decltype(ce.context())>,
                execution_context>;
        { ce.on_work_started() } noexcept;
        { ce.on_work_finished() } noexcept;

        { ce.dispatch(std::move(c)) } -> std::same_as<std::coroutine_handle<>>;
        { ce.post(std::move(w)) };
    };
// end::executor_concept[]

} // capy
} // boost

#endif
