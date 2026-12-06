//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_CORO_CHAIN_HPP
#define BOOST_CAPY_CORO_CHAIN_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/ex/frame_allocator.hpp>

#include <atomic>
#include <coroutine>
#include <memory_resource>
#include <utility>

/*
    Unified work-node and coroutine-chain execution hierarchy.

    frame_cb lays out two function pointers (resume and destroy) matching
    the C++20 coroutine frame prefix so synthetic callback roots can be
    passed as std::coroutine_handle<> without allocating a coroutine
    trampoline. work_node adds an intrusive next pointer so custom
    operations and coroutine chains share a single work_queue.

    chain_state lives in the root promise (or root_work_base) of a
    coroutine segment and tracks both leaf_ (for normal resumption) and
    root_ (for innermost-first teardown). When a coro_chain is reset or
    destroyed without resuming:
    - If its executor context is still running, abandon() redirects leaf_
      to root_ and posts coro_chain{this} back to the bound executor so
      unwinding runs on the executor's serialized context.
    - If the context has already entered shutdown() or an already-posted
      unwind chain is discarded again, abandon() destroys root_ in place.
*/

namespace boost {
namespace capy {

struct frame_cb;
struct work_node;
class chain_state;
class coro_chain;
class chain_queue;
class work_item;
class work_queue;
class execution_context;
class executor_ref;

#if defined(__clang__) && (defined(__i386__) || defined(_M_IX86))
#define BOOST_CAPY_CORO_ABI __attribute__((fastcall))
#elif defined(_MSC_VER) && defined(_M_IX86)
#define BOOST_CAPY_CORO_ABI __cdecl
#else
#define BOOST_CAPY_CORO_ABI
#endif

/** Synthetic coroutine frame prefix for callback handles and work nodes.

    The two function pointers match the C++20 coroutine frame layout
    used by MSVC, GCC, and Clang so @ref handle produces a
    `std::coroutine_handle<>` whose `.resume()` and `.destroy()`
    invoke `resume(this)` and `destroy(this)`.

    @see @ref work_node, @ref root_work_base
*/
struct frame_cb
{
    /// Function invoked when the synthetic handle or work item is resumed.
    void (BOOST_CAPY_CORO_ABI *resume)(frame_cb*) = nullptr;

    /// Function invoked when the synthetic handle or work item is destroyed.
    void (BOOST_CAPY_CORO_ABI *destroy)(frame_cb*) = nullptr;

    /** Return a `std::coroutine_handle<>` addressing this prefix.

        @return A coroutine handle whose `.resume()` and `.destroy()`
            dispatch through @ref resume and @ref destroy.
    */
    std::coroutine_handle<> handle() noexcept
    {
        void* p = this;
#if defined(__GNUC__) || defined(__clang__)
        __asm__("" : "+r"(p) : "m"(*this));
#endif
        return std::coroutine_handle<>::from_address(p);
    }
};

/** Intrusive base node for objects placed into a `work_queue`.

    Derive custom operations, sentinels, or callback nodes from
    `work_node` to enqueue them alongside @ref coro_chain instances
    in a @ref work_queue.

    When owned by a @ref work_item or @ref work_queue, both `resume`
    and `destroy` must be non-null (unless the node is only popped raw),
    `destroy` must not throw, and the node must have no other owner or
    active queue link when enqueued. Sentinels needing no cleanup may
    install a no-op `destroy` hook.

    @see @ref frame_cb, @ref work_item, @ref work_queue, @ref chain_state
*/
struct work_node : frame_cb
{
    /// Intrusive next-pointer used by `work_queue` and `chain_queue`.
    work_node* next = nullptr;
};

/** Own a suspended coroutine chain through an 8-byte move-only RAII handle.

    A `coro_chain` represents unique ownership of a suspended coroutine
    chain obtained from `await_context::park(h)`. Moving transfers
    ownership; calling @ref resume, `operator()`, @ref post,
    @ref dispatch, or @ref release_handle consumes ownership. If a
    non-empty `coro_chain` is destroyed or @ref reset without being
    resumed, it automatically unwinds the coroutine chain from its root
    frame so local destructors run innermost-first (`c`, then `b`,
    then `a`).

    @par Thread Safety
    Distinct objects: Safe.
    Shared objects: Unsafe.

    @par Example
    @par !example example

    @see @ref chain_queue, @ref work_item, @ref work_queue, @ref await_context, @ref Executor
*/
class [[nodiscard]] coro_chain
{
    chain_state* state_ = nullptr;

    friend class chain_state;
    friend class chain_queue;
    friend class work_item;
    friend class work_queue;

    explicit coro_chain(chain_state* state) noexcept
        : state_(state)
    {
    }

public:
    /// Construct an empty handle.
    coro_chain() = default;

    /** Construct by moving ownership from `other`.

        @param other The handle to move from; left empty.
    */
    coro_chain(coro_chain&& other) noexcept
        : state_(std::exchange(other.state_, nullptr))
    {
    }

    /** Assign by moving ownership from `other`.

        If `*this` holds a suspended chain, that chain is unwound first.

        @param other The handle to move from; left empty.
        @return A reference to `*this`.
    */
    coro_chain& operator=(coro_chain&& other) noexcept
    {
        if(this != &other)
        {
            auto* s = std::exchange(other.state_, nullptr);
            reset();
            state_ = s;
        }
        return *this;
    }

    /// Destroy the handle, unwinding any still-held coroutine chain.
    ~coro_chain()
    {
        reset();
    }

    coro_chain(coro_chain const&) = delete;
    coro_chain& operator=(coro_chain const&) = delete;

    /** Check whether this handle owns a suspended coroutine chain.

        @return `true` if non-empty; otherwise `false`.
    */
    explicit operator bool() const noexcept
    {
        return state_ != nullptr;
    }

    /** Unwind the held coroutine chain if non-empty, leaving `*this` empty.
    */
    void reset() noexcept;

    /** Consume ownership, restore the chain's frame allocator, and resume the leaf.

        @pre `static_cast<bool>(*this)` is `true`.
    */
    void resume();

    /** Consume ownership and resume the leaf coroutine.

        Allows `coro_chain` to be submitted directly to foreign move-only
        callable queues such as `boost::asio::post`.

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
    [[nodiscard]] void* release_address() noexcept
    {
        return std::exchange(state_, nullptr);
    }

    /** Reconstruct an owning `coro_chain` from an opaque pointer.

        @param addr Pointer previously returned by @ref release_address,
            or a `chain_state*`.
        @return An owning `coro_chain`.
    */
    static coro_chain from_address(void* addr) noexcept
    {
        return coro_chain{static_cast<chain_state*>(addr)};
    }
};

/** Intrusive FIFO queue of `coro_chain` nodes with zero per-item allocation.

    Links `coro_chain` handles through the `work_node::next` pointer
    stored in each chain's root `chain_state`. Destroying a non-empty
    `chain_queue` pops and unwinds every remaining chain through
    `~coro_chain()`.

    @par Thread Safety
    Distinct objects: Safe.
    Shared objects: Unsafe (caller must synchronize access).

    @par Example
    @par !example example

    @see @ref coro_chain, @ref work_queue
*/
class chain_queue
{
    chain_state* head_ = nullptr;
    chain_state* tail_ = nullptr;

public:
    /// Construct an empty queue.
    chain_queue() = default;

    /** Construct by moving all queued chains from `other`.

        @param other The queue to move from; left empty.
    */
    chain_queue(chain_queue&& other) noexcept
        : head_(std::exchange(other.head_, nullptr))
        , tail_(std::exchange(other.tail_, nullptr))
    {
    }

    /** Assign by moving all queued chains from `other`.

        Any chains currently in `*this` are unwound first.

        @param other The queue to move from; left empty.
        @return A reference to `*this`.
    */
    chain_queue& operator=(chain_queue&& other) noexcept
    {
        if(this != &other)
        {
            chain_queue old(std::move(*this));
            head_ = std::exchange(other.head_, nullptr);
            tail_ = std::exchange(other.tail_, nullptr);
        }
        return *this;
    }

    /// Destroy the queue, unwinding any remaining chains.
    ~chain_queue()
    {
        clear();
    }

    chain_queue(chain_queue const&) = delete;
    chain_queue& operator=(chain_queue const&) = delete;

    /// Check whether the queue contains no chains.
    bool empty() const noexcept
    {
        return head_ == nullptr;
    }

    /** Enqueue a `coro_chain` at the back of the queue.

        No-op if `c` is empty.

        @param c The chain to enqueue; ownership is transferred into the queue.
    */
    void push(coro_chain&& c) noexcept;

    /** Re-insert a `coro_chain` at the front of the queue.

        Used to roll back an enqueued item if posting its invoker throws.

        @param c The chain to push to the front.
    */
    void push_front(coro_chain&& c) noexcept;

    /** Remove and return the front `coro_chain`, or an empty `coro_chain` if empty.

        @return The front `coro_chain`.
    */
    coro_chain pop() noexcept;

    /** Append all elements of `other` to the back of `*this` in O(1).

        @param other The queue to transfer from; left empty.
    */
    void splice(chain_queue&& other) noexcept;

    /** Append all elements of `other` to the back of `*this` in O(1).

        @param other The queue to transfer from; left empty.
    */
    void splice(chain_queue& other) noexcept
    {
        splice(std::move(other));
    }

    /// Pop and unwind every queued chain in the current batch.
    void clear() noexcept;
};

/** Own any `work_node` through an 8-byte move-only RAII handle.

    A `work_item` represents unique ownership of a `work_node` - either
    a coroutine chain (`chain_state`, converted from @ref coro_chain)
    or a custom operation derived from @ref work_node. Calling
    @ref resume or `operator()` consumes ownership and invokes
    `node->resume(node)`. Destroying a non-empty `work_item` or calling
    @ref reset consumes ownership and invokes `node->destroy(node)`.

    @par Thread Safety
    Distinct objects: Safe.
    Shared objects: Unsafe.

    @see @ref work_node, @ref work_queue, @ref coro_chain
*/
class [[nodiscard]] work_item
{
    work_node* node_ = nullptr;

    friend class work_queue;

public:
    /// Construct an empty handle.
    work_item() = default;

    /** Construct taking ownership of `node`.

        @pre `!node || (node->resume && node->destroy)` and `node->destroy` does not throw.
        @param node The work node to own, or `nullptr`.
    */
    explicit work_item(work_node* node) noexcept
        : node_(node)
    {
        BOOST_CAPY_ASSERT(!node || (node->resume && node->destroy));
    }

    /** Construct by converting an owning `coro_chain`.

        @param c The coroutine chain to transfer ownership from; left empty.
    */
    work_item(coro_chain&& c) noexcept;

    /** Construct by moving ownership from `other`.

        @param other The handle to move from; left empty.
    */
    work_item(work_item&& other) noexcept
        : node_(std::exchange(other.node_, nullptr))
    {
    }

    /** Assign by moving ownership from `other`.

        If `*this` holds a work node, that node is destroyed first.

        @param other The handle to move from; left empty.
        @return A reference to `*this`.
    */
    work_item& operator=(work_item&& other) noexcept
    {
        if(this != &other)
        {
            auto* n = std::exchange(other.node_, nullptr);
            reset();
            node_ = n;
        }
        return *this;
    }

    /// Destroy the handle, destroying or unwinding any still-held work node.
    ~work_item()
    {
        reset();
    }

    work_item(work_item const&) = delete;
    work_item& operator=(work_item const&) = delete;

    /** Check whether this handle owns a work node.

        @return `true` if non-empty; otherwise `false`.
    */
    explicit operator bool() const noexcept
    {
        return node_ != nullptr;
    }

    /// Destroy or unwind the held work node if non-empty, leaving `*this` empty.
    void reset() noexcept
    {
        if(auto* n = std::exchange(node_, nullptr))
            n->destroy(n);
    }

    /** Consume ownership and invoke the work node's `resume` function.

        Ownership is released before `node->resume(node)` is called; the
        `resume` hook is responsible for disposing of the node even if it
        throws.

        @pre `static_cast<bool>(*this)` is `true`.
    */
    void resume()
    {
        BOOST_CAPY_ASSERT(node_);
        auto* n = std::exchange(node_, nullptr);
        n->resume(n);
    }

    /** Consume ownership and invoke the work node's `resume` function.

        @pre `static_cast<bool>(*this)` is `true`.
    */
    void operator()()
    {
        resume();
    }

    /** Peek at the underlying `work_node` pointer without consuming ownership.

        @return The held `work_node*`, or `nullptr` if empty.
    */
    work_node* target() const noexcept
    {
        return node_;
    }

    /** Release ownership of the `work_node` pointer without invoking `resume` or `destroy`.

        @return The previously held `work_node*`, or `nullptr`.
    */
    [[nodiscard]] work_node* release() noexcept
    {
        return std::exchange(node_, nullptr);
    }
};

/** Intrusive FIFO queue of `work_item` nodes with zero per-item allocation.

    Links both @ref coro_chain instances and custom @ref work_node
    operations in a single ordered queue through `work_node::next`.
    Destroying a non-empty `work_queue` pops and resets every remaining
    item through `~work_item()`.

    @par Thread Safety
    Distinct objects: Safe.
    Shared objects: Unsafe (caller must synchronize access).

    @see @ref work_item, @ref work_node, @ref chain_queue
*/
class work_queue
{
    work_node* head_ = nullptr;
    work_node* tail_ = nullptr;

    void push_node(work_node* n) noexcept
    {
        if(!n)
            return;
        BOOST_CAPY_ASSERT(n->resume && n->destroy);
        n->next = nullptr;
        if(tail_)
            tail_->next = n;
        else
            head_ = n;
        tail_ = n;
    }

public:
    /// Construct an empty queue.
    work_queue() = default;

    /** Construct by moving all queued items from `other`.

        @param other The queue to move from; left empty.
    */
    work_queue(work_queue&& other) noexcept
        : head_(std::exchange(other.head_, nullptr))
        , tail_(std::exchange(other.tail_, nullptr))
    {
    }

    /** Assign by moving all queued items from `other`.

        Any items currently in `*this` are reset first.

        @param other The queue to move from; left empty.
        @return A reference to `*this`.
    */
    work_queue& operator=(work_queue&& other) noexcept
    {
        if(this != &other)
        {
            work_queue old(std::move(*this));
            head_ = std::exchange(other.head_, nullptr);
            tail_ = std::exchange(other.tail_, nullptr);
        }
        return *this;
    }

    /// Destroy the queue, resetting any remaining items.
    ~work_queue()
    {
        clear();
    }

    work_queue(work_queue const&) = delete;
    work_queue& operator=(work_queue const&) = delete;

    /// Check whether the queue contains no items.
    bool empty() const noexcept
    {
        return head_ == nullptr;
    }

    /** Enqueue a `work_item` at the back of the queue.

        @param w The item to enqueue; ownership is transferred into the queue.
    */
    void push(work_item&& w) noexcept
    {
        push_node(w.release());
    }

    /** Enqueue a `coro_chain` at the back of the queue.

        @param c The chain to enqueue; ownership is transferred into the queue.
    */
    void push(coro_chain&& c) noexcept;

    /** Enqueue a `work_node` at the back of the queue.

        @pre `!node || (node->resume && node->destroy)` and `node->destroy` does not throw.
        @param node The work node to enqueue; ownership is transferred into the queue.
    */
    void push(work_node* node) noexcept
    {
        push_node(node);
    }

    /** Re-insert a `work_item` at the front of the queue.

        @param w The item to push to the front.
    */
    void push_front(work_item&& w) noexcept
    {
        auto* n = w.release();
        if(!n)
            return;
        n->next = head_;
        head_ = n;
        if(!tail_)
            tail_ = n;
    }

    /** Remove and return the front `work_item`, or an empty `work_item` if empty.

        @return The front `work_item`.
    */
    work_item pop() noexcept
    {
        if(!head_)
            return {};
        auto* n = head_;
        head_ = n->next;
        n->next = nullptr;
        if(!head_)
            tail_ = nullptr;
        return work_item{n};
    }

    /** Append all elements of `other` to the back of `*this` in O(1).

        @param other The queue to transfer from; left empty.
    */
    void splice(work_queue&& other) noexcept
    {
        splice(other);
    }

    /** Append all elements of `other` to the back of `*this` in O(1).

        @param other The queue to transfer from; left empty.
    */
    void splice(work_queue& other) noexcept
    {
        if(this == &other || !other.head_)
            return;
        if(tail_)
            tail_->next = other.head_;
        else
            head_ = other.head_;
        tail_ = other.tail_;
        other.head_ = nullptr;
        other.tail_ = nullptr;
    }

    /// Pop and reset every queued item in the current batch.
    void clear() noexcept
    {
        auto* h = std::exchange(head_, nullptr);
        tail_ = nullptr;
        while(h)
        {
            auto* n = h;
            h = n->next;
            n->next = nullptr;
            work_item{n}.reset();
        }
    }
};

} // namespace capy
} // namespace boost

#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/executor_ref.hpp>

namespace boost {
namespace capy {

/** Shared state for a coroutine chain segment, stored in the root promise.

    Derives from @ref work_node so a `chain_state` can be linked into
    both a @ref chain_queue and a mixed @ref work_queue.

    @see @ref coro_chain, @ref chain_queue, @ref work_node, @ref root_promise_base
*/
class chain_state : public work_node
{
    friend class coro_chain;
    friend class chain_queue;
    friend class work_item;
    friend class work_queue;

    std::coroutine_handle<> leaf_;
    std::coroutine_handle<> root_;
    executor_ref ex_;
    std::pmr::memory_resource* alloc_ = nullptr;
    std::atomic<bool> unwinding_{false};
#ifndef NDEBUG
    bool parked_ = false;
#endif

    static void BOOST_CAPY_CORO_ABI do_resume(frame_cb* p)
    {
        static_cast<chain_state*>(p)->resume();
    }

    static void BOOST_CAPY_CORO_ABI do_destroy(frame_cb* p) noexcept
    {
        static_cast<chain_state*>(p)->abandon();
    }

    /// Unwind the segment on its executor, or in place if already shut down.
    BOOST_CAPY_NOINLINE void abandon() noexcept
    {
#ifndef NDEBUG
        parked_ = false;
#endif
        if(!unwinding_.exchange(true, std::memory_order_acq_rel) &&
            ex_ && !ex_.context().is_shutdown())
        {
            leaf_ = root_;
            alloc_ = nullptr;
            auto ex = ex_;
            ex.post(coro_chain{this});
        }
        else if(root_)
        {
            std::exchange(root_, nullptr).destroy();
        }
    }

public:
    /// Construct an unbound chain state with `work_node` dispatch hooks installed.
    chain_state() noexcept
        : work_node{{&do_resume, &do_destroy}, nullptr}
    {
    }

    chain_state(chain_state const&) = delete;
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
        parked_ = true;
#endif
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

        @param leaf The suspended coroutine handle.
        @param alloc The active frame allocator for resumption.
    */
    void set_leaf(
        std::coroutine_handle<> leaf,
        std::pmr::memory_resource* alloc = nullptr) noexcept
    {
#ifndef NDEBUG
        BOOST_CAPY_ASSERT(!parked_);
        parked_ = true;
#endif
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

    /// Mark this state as armed for an initial root start.
    void arm_root() noexcept
    {
#ifndef NDEBUG
        BOOST_CAPY_ASSERT(!parked_);
        parked_ = true;
#endif
    }

    /// Clear the parked debug flag and return the leaf handle.
    std::coroutine_handle<> consume_leaf() noexcept
    {
#ifndef NDEBUG
        parked_ = false;
#endif
        return leaf_;
    }

    /// Resume the parked leaf coroutine with frame-allocator TLS protection.
    void resume()
    {
#ifndef NDEBUG
        parked_ = false;
#endif
        BOOST_CAPY_ASSERT(leaf_);
        auto*& slot = detail::current_frame_allocator_ref();
        struct guard
        {
            std::pmr::memory_resource** slot;
            std::pmr::memory_resource* saved;
            ~guard() noexcept
            {
                *slot = saved;
            }
        } g{&slot, slot};
        if(g.saved != alloc_)
            slot = alloc_;
        leaf_.resume();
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
};

inline void
coro_chain::reset() noexcept
{
    if(state_)
        std::exchange(state_, nullptr)->abandon();
}

inline void
coro_chain::resume()
{
    BOOST_CAPY_ASSERT(state_);
    std::exchange(state_, nullptr)->resume();
}

inline void
coro_chain::post()
{
    BOOST_CAPY_ASSERT(state_);
    state_->post(std::move(*this));
}

inline std::coroutine_handle<>
coro_chain::dispatch()
{
    BOOST_CAPY_ASSERT(state_);
    return state_->dispatch(std::move(*this));
}

inline std::coroutine_handle<>
coro_chain::release_handle() noexcept
{
    if(auto* s = std::exchange(state_, nullptr))
        return s->consume_leaf();
    return {};
}

inline std::coroutine_handle<>
coro_chain::handle() const noexcept
{
    return state_ ? state_->handle() : std::coroutine_handle<>{};
}

inline void
chain_queue::push(coro_chain&& c) noexcept
{
    auto* s = std::exchange(c.state_, nullptr);
    if(!s)
        return;
    s->next = nullptr;
    if(tail_)
        tail_->next = s;
    else
        head_ = s;
    tail_ = s;
}

inline void
chain_queue::push_front(coro_chain&& c) noexcept
{
    auto* s = std::exchange(c.state_, nullptr);
    if(!s)
        return;
    s->next = head_;
    head_ = s;
    if(!tail_)
        tail_ = s;
}

inline coro_chain
chain_queue::pop() noexcept
{
    if(!head_)
        return {};
    auto* s = head_;
    head_ = static_cast<chain_state*>(s->next);
    s->next = nullptr;
    if(!head_)
        tail_ = nullptr;
    return coro_chain{s};
}

inline void
chain_queue::splice(chain_queue&& other) noexcept
{
    if(this == &other || !other.head_)
        return;
    if(tail_)
        tail_->next = other.head_;
    else
        head_ = other.head_;
    tail_ = other.tail_;
    other.head_ = nullptr;
    other.tail_ = nullptr;
}

inline void
chain_queue::clear() noexcept
{
    auto* h = std::exchange(head_, nullptr);
    tail_ = nullptr;
    while(h)
    {
        auto* s = h;
        h = static_cast<chain_state*>(s->next);
        s->next = nullptr;
        coro_chain{s}.reset();
    }
}

inline
work_item::work_item(coro_chain&& c) noexcept
    : node_(std::exchange(c.state_, nullptr))
{
}

inline void
work_queue::push(coro_chain&& c) noexcept
{
    push_node(std::exchange(c.state_, nullptr));
}

} // namespace capy
} // namespace boost

#endif
