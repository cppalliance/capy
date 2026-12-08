//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_EX_ROOT_PROMISE_BASE_HPP
#define BOOST_CAPY_EX_ROOT_PROMISE_BASE_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/ex/context_awaitable_promise_base.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/ex/executor_ref.hpp>
#include <boost/capy/ex/frame_cb.hpp>

#include <coroutine>
#include <functional>
#include <memory_resource>
#include <optional>
#include <stop_token>
#include <type_traits>
#include <utility>

/*
    Root promise and non-coroutine root base classes for chain segments.

    root_promise_base embeds chain_state and await_context in a coroutine
    promise and wraps awaited ContextAwaitables in detail::root_awaiter so
    an abandoned segment skips the child's await_resume() and returns
    std::nullopt (or false for void awaitables) when resumed at root_.

    root_work_base provides a synthetic frame_cb root handle, chain_state,
    and await_context for non-coroutine roots (such as sender operation
    states and callback bridges). Its do_resume hook checks
    chain_.abandoned() and dispatches to Derived::on_abandon() on unwind or
    Derived::on_resume() on completion; the derived object must keep the
    awaited child alive until on_abandon() or on_resume() destroys it.
*/

namespace boost {
namespace capy {

namespace detail {

template<class Decayed, class PromiseBase>
struct root_awaiter
{
    context_awaiter<Decayed, PromiseBase> inner_;
    PromiseBase* p_;

    bool await_ready() noexcept
    {
        return inner_.await_ready();
    }

    template<class Promise>
    auto await_suspend(std::coroutine_handle<Promise> h) noexcept
    {
        return inner_.await_suspend(h);
    }

    auto await_resume()
    {
        using R = decltype(inner_.await_resume());
        bool const unwinding = p_->chain_unwound();
        if constexpr (std::is_void_v<R>)
        {
            if(unwinding)
            {
                set_current_frame_allocator(
                    p_->environment()->frame_allocator);
                return false;
            }
            inner_.await_resume();
            return true;
        }
        else if constexpr (std::is_lvalue_reference_v<R>)
        {
            using Ref = std::reference_wrapper<std::remove_reference_t<R>>;
            if(unwinding)
            {
                set_current_frame_allocator(
                    p_->environment()->frame_allocator);
                return std::optional<Ref>();
            }
            return std::optional<Ref>(inner_.await_resume());
        }
        else
        {
            using V = std::remove_cvref_t<R>;
            if(unwinding)
            {
                set_current_frame_allocator(
                    p_->environment()->frame_allocator);
                return std::optional<V>();
            }
            return std::optional<V>(inner_.await_resume());
        }
    }
};

} // namespace detail

/** Mixin for custom root coroutine promises that own a coroutine chain segment.

    Inherits @ref context_awaitable_promise_base and embeds both the
    segment's @ref chain_state and @ref await_context. A custom root
    coroutine calls @ref bind_chain from its `get_return_object()` (or
    constructor) to establish itself as the segment root.

    @tparam Derived The derived promise type (CRTP pattern).

    @see @ref context_awaitable_promise_base, @ref coro_chain, @ref await_context, @ref root_work_base
*/
template<typename Derived>
class root_promise_base
    : public context_awaitable_promise_base<Derived>
{
protected:
    /// The embedded chain state for this root segment.
    ::boost::capy::chain_state chain_;

    /// The execution environment for this root segment.
    await_context env_;

public:
    /** Bind the root coroutine handle, executor, stop token, and allocator.

        Initializes the embedded chain state and execution environment,
        and registers the environment on this promise.

        @param self The coroutine handle of the root coroutine.
        @param ex The executor the segment runs on.
        @param st Optional stop token for the segment.
        @param alloc Optional frame allocator for the segment.
    */
    void bind_chain(
        std::coroutine_handle<Derived> self,
        executor_ref ex,
        std::stop_token st = {},
        std::pmr::memory_resource* alloc = nullptr) noexcept
    {
        env_.executor = ex;
        env_.stop_token = std::move(st);
        env_.frame_allocator = alloc;
        env_.chain = &chain_;
        chain_.bind(self, env_.executor, alloc);
        this->set_environment(&env_);
    }

    /** Check whether the segment was unwound after being abandoned.

        @return `true` if the chain was abandoned; otherwise `false`.
    */
    bool chain_unwound() const noexcept
    {
        return chain_.abandoned();
    }

    /// Return the embedded chain state.
    ::boost::capy::chain_state& state() noexcept
    {
        return chain_;
    }

    /// Return the embedded chain state.
    ::boost::capy::chain_state& chain_state() noexcept
    {
        return chain_;
    }

    /** Transform an awaitable so `await_resume()` yields an optional or bool on unwind.

        When the segment is resumed to unwind after abandonment, the
        child awaitable never completed, so `await_resume()` restores
        the frame allocator and returns `std::nullopt` (or `false` for
        `void` awaitables) without calling the child's `await_resume()`.

        For a `ContextAwaitable` returning `R`:
        - `void` yields `bool` (`true` on completion, `false` on unwind).
        - an lvalue reference `T&` yields `std::optional<std::reference_wrapper<T>>`.
        - any other type yields `std::optional<std::remove_cvref_t<R>>`.

        The child is stored by value (`std::decay_t<A>`) inside the
        returned awaiter: lvalues are copied and move-only awaitables
        (such as @ref task) must be passed as rvalues (`co_await std::move(child)`).

        @tparam A The awaitable type.
        @param a The child awaitable.
        @return An awaiter yielding `std::optional<...>` or `bool` for a
            @ref ContextAwaitable, or `a` forwarded unchanged otherwise.
    */
    template<typename A>
    decltype(auto) transform_awaitable(A&& a)
    {
        using Decayed = std::decay_t<A>;
        if constexpr (ContextAwaitable<Decayed>)
        {
            return detail::root_awaiter<Decayed, root_promise_base>{
                detail::context_awaiter<Decayed, root_promise_base>{
                    std::forward<A>(a), this},
                this};
        }
        else
        {
            return std::forward<A>(a);
        }
    }
};

/** CRTP base class for non-coroutine roots that start and await a `ContextAwaitable` chain.

    Provides a synthetic @ref frame_cb coroutine handle, an embedded
    @ref chain_state, and an @ref await_context so non-coroutine
    operation states (such as P2300 sender `operation_state`s and
    callback bridges) can launch a `ContextAwaitable` without allocating
    a trampoline coroutine frame.

    The derived class calls @ref bind_chain to obtain the synthetic
    handle `h`, checks `await_ready()` first (invoking `on_resume()`
    directly when ready), and otherwise calls `await_suspend(h, &env_)`.
    If `await_suspend` returns `void`, the operation has suspended; if
    it returns `bool`, `false` means ready (`on_resume()`); if it
    returns a `std::coroutine_handle<>`, non-noop handles must be
    resumed via @ref safe_resume (since non-coroutine code cannot
    perform symmetric transfer and the launched coroutine may modify
    the thread-local frame allocator). `detail::call_await_suspend`
    normalizes all three return forms.

    The derived class must provide:
    - `void on_resume()` - invoked when the awaited operation completes
      and transfers control to the synthetic root handle.
    - `void on_abandon() noexcept` - invoked when the chain is unwound
      without completing. Must destroy or reset the awaited child while
      `chain_` and `env_` are still alive before destroying `*this`.

    @tparam Derived The derived operation state type (CRTP pattern).

    @see @ref frame_cb, @ref frame_cb_target, @ref chain_state, @ref root_promise_base
*/
template<typename Derived>
class root_work_base : private frame_cb
{
    static void do_resume(frame_cb* p)
    {
        auto* self = static_cast<Derived*>(static_cast<root_work_base*>(p));
        if(self->chain_.abandoned())
            self->on_abandon();
        else
            self->on_resume();
    }

    static void do_destroy(frame_cb* p) noexcept
    {
        static_cast<Derived*>(static_cast<root_work_base*>(p))->on_abandon();
    }

protected:
    /// The embedded chain state for this root segment.
    ::boost::capy::chain_state chain_;

    /// The execution environment for this root segment.
    await_context env_;

public:
    /// Construct the base with `frame_cb` hooks installed.
    root_work_base() noexcept
        : frame_cb(frame_cb_target<&do_resume, &do_destroy>{})
    {
    }

    /// Copy construction is disabled.
    root_work_base(root_work_base const&) = delete;

    /// Copy assignment is disabled.
    root_work_base& operator=(root_work_base const&) = delete;

    /** Bind this non-coroutine root's synthetic handle to `chain_` and `env_`.

        @param ex The executor the segment runs on.
        @param st Optional stop token for the segment.
        @param alloc Optional frame allocator for the segment.
        @return The synthetic `std::coroutine_handle<>` representing this root.
    */
    std::coroutine_handle<> bind_chain(
        executor_ref ex,
        std::stop_token st = {},
        std::pmr::memory_resource* alloc = nullptr) noexcept
    {
        env_ = await_context{ex, std::move(st), alloc, &chain_};
        auto h = this->handle();
        chain_.bind(h, env_.executor, alloc);
        return h;
    }

    /// Check whether the segment was unwound after being abandoned.
    bool chain_unwound() const noexcept
    {
        return chain_.abandoned();
    }
};

} // namespace capy
} // namespace boost

#endif
