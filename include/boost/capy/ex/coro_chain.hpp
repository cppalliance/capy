//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_EX_CORO_CHAIN_HPP
#define BOOST_CAPY_EX_CORO_CHAIN_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/ex/frame_allocator.hpp>
#include <boost/capy/ex/work.hpp>

#include <atomic>
#include <coroutine>
#include <memory_resource>
#include <tuple>
#include <utility>

/*
    C++20 coroutine-chain specialization built on ex/work.hpp.

    chain_state lives in the root promise (or root_work_base) of a
    coroutine segment and tracks both leaf_ (for normal resumption) and
    root_ (for innermost-first teardown). coro_chain inherits publicly
    from work_item so coro_chain&& binds directly to Executor::post(work_item&&)
    and work_queue::push(work_item&&) with zero overhead.

    When a coro_chain is reset or destroyed without resuming:
    - If its executor context is still running, abandon() redirects leaf_
      to root_ and posts coro_chain{this} back to the bound executor so
      unwinding runs on the executor's serialized context.
    - If the context has already entered shutdown() or an already-posted
      unwind chain is discarded again, abandon() destroys root_ in place.
*/

namespace boost {
namespace capy {

class chain_state;
class coro_chain;

/** Resume a coroutine while preserving the thread-local frame allocator.

    Saves the current thread-local frame allocator, calls `h.resume()`,
    and restores the saved value when `resume()` returns.

    @note An exception escaping the resumed coroutine calls
    `std::terminate`.

    @param h The coroutine handle to resume.

    @see @ref get_current_frame_allocator, @ref set_current_frame_allocator
*/
// tag::safe_resume[]
inline void
safe_resume(std::coroutine_handle<> h) noexcept
{
    auto*& slot = detail::current_frame_allocator_ref();
    auto* const saved = slot;
    h.resume();
    slot = saved;
}
// end::safe_resume[]

/** Own a suspended coroutine chain through a one-pointer move-only RAII handle.

    A `coro_chain` inherits publicly from @ref work_item and represents
    unique ownership of a suspended coroutine chain obtained from
    `await_context::park(h)`. Moving transfers ownership; calling
    @ref resume, `operator()`, @ref post, @ref dispatch, or
    @ref release_handle consumes ownership. Because `coro_chain` derives
    from `work_item`, `coro_chain&&` binds directly to
    `Executor::post(work_item&&)` and `work_queue::push(work_item&&)`.

    If a non-empty `coro_chain` is destroyed or @ref work_item::reset
    without being resumed, it automatically unwinds the coroutine chain
    from its root frame so local destructors run innermost-first (`c`,
    then `b`, then `a`).

    @note Each frame in the chain is destroyed by the destructor of the
    frame awaiting it. Unwinding consumes call-stack space proportional
    to the chain's coroutine nesting depth.

    @par Thread Safety
    Distinct objects: Safe.
    Shared objects: Unsafe.

    @par Example
    @par !example example

    @see @ref work_item, @ref work_queue, @ref await_context, @ref Executor
*/
class [[nodiscard]] coro_chain : public work_item
{
    friend class chain_state;

    explicit coro_chain(chain_state* state) noexcept;
    chain_state* state() const noexcept;

public:
    /// Construct an empty handle.
    coro_chain() = default;

    /** Construct by moving ownership from `other`.

        @param other The handle to move from; left empty.
    */
    coro_chain(coro_chain&& other) noexcept
        : work_item(std::move(other))
    {
    }

    /** Assign by moving ownership from `other`.

        If `*this` holds a suspended chain, that chain is unwound first.

        @param other The handle to move from; left empty.
        @return A reference to `*this`.
    */
    coro_chain& operator=(coro_chain&& other) noexcept
    {
        work_item::operator=(std::move(other));
        return *this;
    }

    /// Destroy the handle, unwinding any still-held coroutine chain.
    ~coro_chain() = default;

    /// Copy construction is disabled.
    coro_chain(coro_chain const&) = delete;

    /// Copy assignment is disabled.
    coro_chain& operator=(coro_chain const&) = delete;

    /** Consume ownership, restore the chain's frame allocator, and resume the leaf.

        @pre `static_cast<bool>(*this)` is `true`.
    */
    void resume();

    /** Consume ownership and resume the leaf coroutine.

        @pre `static_cast<bool>(*this)` is `true`.
    */
    void operator()()
    {
        resume();
    }

    /** Post this chain to its bound executor, consuming ownership on success.

        If the executor's `post` throws, `*this` retains ownership of the
        chain.

        @pre `static_cast<bool>(*this)` is `true` and its `chain_state` has a bound executor.
    */
    void post();

    /** Dispatch this chain through its bound executor for symmetric transfer.

        If the executor's `dispatch` throws, `*this` retains ownership of the
        chain.

        @pre `static_cast<bool>(*this)` is `true` and its `chain_state` has a bound executor.
        @return The coroutine handle to transfer to, or `std::noop_coroutine()`.
    */
    [[nodiscard]] std::coroutine_handle<> dispatch();

    /** Consume ownership and return the raw leaf handle for inline symmetric transfer.

        @return The leaf coroutine handle, or `{}` if `*this` was empty.
    */
    [[nodiscard]] std::coroutine_handle<> release_handle() noexcept;

    /** Peek at the raw leaf handle without consuming ownership.

        @return The leaf coroutine handle, or `{}` if `*this` is empty.
    */
    [[nodiscard]] std::coroutine_handle<> handle() const noexcept;

    /** Release ownership as an opaque pointer for C APIs and kernel proactor queues.

        The caller becomes responsible for reconstructing a `coro_chain`
        via @ref from_address so the chain is either resumed or unwound.

        @return Opaque pointer representing the chain state, or `nullptr`.
    */
    [[nodiscard]] void* release_address() noexcept;

    /** Reconstruct an owning `coro_chain` from an opaque pointer.

        @param addr Pointer previously returned by @ref release_address,
            a `chain_state*`, or `nullptr` (producing an empty `coro_chain`).
        @return An owning `coro_chain`.
    */
    static coro_chain from_address(void* addr) noexcept;
};

} // namespace capy
} // namespace boost

#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/executor_ref.hpp>

namespace boost {
namespace capy {

/** Shared state for a coroutine chain segment, stored in the root promise or `root_work_base`.

    Derives from @ref work_node so a `chain_state` can be linked into
    a @ref work_queue and submitted to `Executor::post(work_item&&)`.

    @see @ref coro_chain, @ref work_node, @ref work_queue, @ref root_promise_base, @ref root_work_base
*/
class chain_state : public work_node
{
    friend class coro_chain;

    std::coroutine_handle<> leaf_;
    std::coroutine_handle<> root_;
    executor_ref ex_;
    std::pmr::memory_resource* alloc_ = nullptr;
    std::atomic<bool> unwinding_{false};
    bool parked_ = false;

    static void do_resume(work_node* p)
    {
        static_cast<chain_state*>(p)->resume();
    }

    static void do_destroy(work_node* p) noexcept
    {
        static_cast<chain_state*>(p)->abandon();
    }

public:
    /// Construct an unbound chain state with `work_node` dispatch hooks installed.
    chain_state() noexcept
        : work_node{&do_resume, &do_destroy, nullptr}
    {
    }

    /// Copy construction is disabled.
    chain_state(chain_state const&) = delete;

    /// Copy assignment is disabled.
    chain_state& operator=(chain_state const&) = delete;

    /** Bind the state to its multi-frame segment root and executor.

        @param root The root coroutine handle that owns the segment.
        @param ex The executor the segment runs on; must outlive the chain.
        @param alloc The initial frame allocator for the segment.
    */
    void bind(
        std::coroutine_handle<> root,
        executor_ref ex,
        std::pmr::memory_resource* alloc = nullptr) noexcept
    {
        root_ = root;
        leaf_ = root;
        ex_ = ex;
        alloc_ = alloc;
    }

    /** Bind the state to its root and immediately park a leaf handle.

        Avoids writing `leaf_` twice when launching a root with an initial
        child coroutine.

        @pre No unconsumed parked handle is currently held (`!is_parked()`
            in debug builds).
        @param root The root coroutine handle that owns the segment.
        @param leaf The initial leaf coroutine handle to park.
        @param ex The executor the segment runs on; must outlive the chain.
        @param alloc The initial frame allocator for the segment.
        @return An owning `coro_chain` for the parked leaf.
    */
    [[nodiscard]] coro_chain bind_and_park(
        std::coroutine_handle<> root,
        std::coroutine_handle<> leaf,
        executor_ref ex,
        std::pmr::memory_resource* alloc = nullptr) noexcept
    {
#ifndef NDEBUG
        BOOST_CAPY_ASSERT(!parked_);
#endif
        parked_ = true;
        root_ = root;
        leaf_ = leaf;
        ex_ = ex;
        alloc_ = alloc;
        return coro_chain{this};
    }

    /** Bind the state to a standalone single-frame root coroutine.

        @param self The coroutine handle, which is both leaf and root.
        @param alloc Optional initial frame allocator for the root.
    */
    void bind_root(
        std::coroutine_handle<> self,
        std::pmr::memory_resource* alloc = nullptr) noexcept
    {
        root_ = self;
        leaf_ = self;
        ex_ = {};
        alloc_ = alloc;
    }

    /** Record the leaf handle currently suspended on this chain.

        @pre No unconsumed parked handle is currently held (`!is_parked()`
            in debug builds).
        @param leaf The suspended coroutine handle.
        @param alloc The active frame allocator for resumption.
    */
    void set_leaf(
        std::coroutine_handle<> leaf,
        std::pmr::memory_resource* alloc = nullptr) noexcept
    {
#ifndef NDEBUG
        BOOST_CAPY_ASSERT(!parked_);
#endif
        parked_ = true;
        leaf_ = leaf;
        alloc_ = alloc;
    }

    /// Return the currently parked leaf handle.
    std::coroutine_handle<> handle() const noexcept
    {
        return leaf_;
    }

    /// Return the executor bound to this segment.
    executor_ref executor() const noexcept
    {
        return ex_;
    }

    /// Check whether this segment is unwinding after being abandoned.
    bool abandoned() const noexcept
    {
        return unwinding_.load(std::memory_order_acquire);
    }

#ifndef NDEBUG
    /// Return true in debug builds while a parked handle has not been consumed.
    bool is_parked() const noexcept
    {
        return parked_;
    }
#endif

    /// Mark this state as armed for an initial root launch.
    void arm_root() noexcept
    {
        parked_ = true;
    }

    /// Clear the parked debug flag and return the leaf handle.
    std::coroutine_handle<> consume_leaf() noexcept
    {
        parked_ = false;
        return leaf_;
    }

    /// Resume the parked leaf coroutine with frame-allocator TLS protection.
    void resume()
    {
        parked_ = false;
        auto*& slot = detail::current_frame_allocator_ref();
        auto* const saved = slot;
        if(saved != alloc_)
            slot = alloc_;
        // Explicit try/catch rather than a local RAII guard: MSVC /O2
        // treats __builtin_coro_resume as non-throwing and omits unwind
        // tables for automatic destructors around leaf_.resume().
        try
        {
            leaf_.resume();
        }
        catch(...)
        {
            slot = saved;
            throw;
        }
        slot = saved;
    }

    /** Post `c` through the bound executor.

        Transfers ownership of `c` on success; if the executor's `post`
        throws, `c` remains held by the caller.

        @pre `static_cast<bool>(ex_)` is `true`.
        @param c The coroutine chain to post.
    */
    void post(coro_chain&& c)
    {
        BOOST_CAPY_ASSERT(static_cast<bool>(ex_));
        auto ex = ex_;
        ex.post(std::move(c));
    }

    /** Dispatch `c` through the bound executor.

        Transfers ownership of `c` on success; if the executor's `dispatch`
        throws, `c` remains held by the caller.

        @pre `static_cast<bool>(ex_)` is `true`.
        @param c The coroutine chain to dispatch.
        @return The coroutine handle to transfer to, or `std::noop_coroutine()`.
    */
    [[nodiscard]] std::coroutine_handle<> dispatch(coro_chain&& c)
    {
        BOOST_CAPY_ASSERT(static_cast<bool>(ex_));
        auto ex = ex_;
        return ex.dispatch(std::move(c));
    }

    /** Unwind the segment on its bound executor, or destroy the root in place.

        If a bound executor's context is still running, redirects `leaf_` to
        `root_` and posts `coro_chain{this}` back to `ex_`. If the context
        has entered shutdown, no executor is bound, or an already-posted
        unwind chain is discarded again, destroys `root_` in place.

        @par Postconditions
        `abandoned()` returns `true` on every path, and already does
        while frames are destroyed in place, so lent frames destroyed
        by the unwind observe it through `await_context::is_unwinding()`.

        @note Destroying `root_` unwinds nested frames recursively, using
        call-stack space proportional to the segment's nesting depth. If
        posting the unwind chain throws, `std::terminate` is called without
        destroying `root_` on the calling thread.
    */
    BOOST_CAPY_NOINLINE void abandon() noexcept
    {
        parked_ = false;
        if(!unwinding_.exchange(true, std::memory_order_acq_rel) &&
            ex_ && !ex_.context().is_shutdown())
        {
            leaf_ = root_;
            alloc_ = nullptr;
            auto ex = ex_;
            coro_chain c{this};
            struct guard
            {
                coro_chain* p;
                ~guard()
                {
                    if(p)
                        std::ignore = p->release();
                }
            } g{&c};
            ex.post(std::move(c));
            g.p = nullptr;
        }
        else if(root_)
        {
            std::exchange(root_, nullptr).destroy();
        }
    }
};

inline
coro_chain::coro_chain(chain_state* state) noexcept
    : work_item(static_cast<work_node*>(state))
{
}

inline chain_state*
coro_chain::state() const noexcept
{
    return static_cast<chain_state*>(node_);
}

inline void
coro_chain::resume()
{
    BOOST_CAPY_ASSERT(node_);
    static_cast<chain_state*>(std::exchange(node_, nullptr))->resume();
}

inline void
coro_chain::post()
{
    BOOST_CAPY_ASSERT(node_);
    state()->post(std::move(*this));
}

inline std::coroutine_handle<>
coro_chain::dispatch()
{
    BOOST_CAPY_ASSERT(node_);
    return state()->dispatch(std::move(*this));
}

inline std::coroutine_handle<>
coro_chain::release_handle() noexcept
{
    if(auto* n = std::exchange(node_, nullptr))
        return static_cast<chain_state*>(n)->consume_leaf();
    return {};
}

inline std::coroutine_handle<>
coro_chain::handle() const noexcept
{
    return node_ ? state()->handle() : std::coroutine_handle<>{};
}

inline void*
coro_chain::release_address() noexcept
{
    return static_cast<chain_state*>(std::exchange(node_, nullptr));
}

inline coro_chain
coro_chain::from_address(void* addr) noexcept
{
    return coro_chain{static_cast<chain_state*>(addr)};
}

} // namespace capy
} // namespace boost

#endif
