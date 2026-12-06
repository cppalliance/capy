//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_AWAIT_CONTEXT_HPP
#define BOOST_CAPY_AWAIT_CONTEXT_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/ex/executor_ref.hpp>

#include <coroutine>
#include <memory_resource>
#include <stop_token>

namespace boost {
namespace capy {

/** Carries the executor, stop token, and frame allocator through a coroutine chain.

    This struct bundles the environment passed through coroutine
    chains by the @ref ContextAwaitable protocol. It contains the
    executor for resumption, a stop token for cancellation, and an
    optional frame allocator for coroutine frame allocation.

    @par Lifetime

    The code that starts a chain owns the `await_context`. Examples are
    @ref run_async, @ref run, a `when_all` or `when_any` branch, or a
    user promise. The owner guarantees it outlives all tasks and
    awaitables in the started chain. Awaitables receive
    `await_context const*` in `await_suspend` and should store it
    directly, never copy the pointed-to object. The referenced executor
    and allocator must remain valid for the lifetime of any coroutine
    using this environment.

    @par Thread Safety
    The coroutines of a chain read the environment without
    synchronization, so it must not change after the chain starts.

    @par Example
    @par !example example

    @see @ref ContextAwaitable, @ref ContextRunnable, @ref coro_chain
*/
struct await_context
{
    /** The executor for coroutine resumption. */
    executor_ref executor;

    /** The stop token for cancellation propagation. */
    std::stop_token stop_token;

    /** The frame allocator for coroutine frame allocation.

        When null, the default allocator is used.
    */
    std::pmr::memory_resource* frame_allocator = nullptr;

    /** The shared chain state for the segment running in this environment.

        Set by whatever started the segment (`run_async`, `run` on
        another executor, a `when_all` or `when_any` branch,
        @ref root_promise_base, or @ref root_work_base). An awaitable
        that parks or queues a coroutine calls @ref park to obtain an
        owning @ref coro_chain.
    */
    chain_state* chain = nullptr;

    /** Record `h` as the parked leaf coroutine and return an owning `coro_chain`.

        @pre `chain != nullptr` and `chain` does not already hold an
            unconsumed parked handle (`!is_parked()` in debug builds).
        @param h The suspended leaf coroutine handle.
        @return An armed @ref coro_chain owning the suspended chain.
    */
    coro_chain park(std::coroutine_handle<> h) const noexcept
    {
        BOOST_CAPY_ASSERT(chain);
        chain->set_leaf(h, frame_allocator);
        return coro_chain::from_address(chain);
    }

    /** Check whether the chain segment is currently unwinding after abandonment.

        @return `true` if the segment is unwinding; otherwise `false`.
    */
    bool is_unwinding() const noexcept
    {
        return chain && chain->abandoned();
    }

#ifndef NDEBUG
    /// Return true in debug builds if a parked handle has not yet been consumed.
    bool is_parked() const noexcept
    {
        return chain && chain->is_parked();
    }
#endif
};

} // capy
} // boost

#endif
