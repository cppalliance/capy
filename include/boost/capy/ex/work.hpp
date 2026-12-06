//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_EX_WORK_HPP
#define BOOST_CAPY_EX_WORK_HPP

#include <boost/capy/detail/config.hpp>

#include <utility>

/*
    Coroutine-agnostic intrusive work execution hierarchy.

    frame_cb lays out two function pointers (resume and destroy) matching
    the C++20 coroutine frame prefix used by MSVC, GCC, and Clang.
    work_node adds an intrusive next pointer so coroutine chains, native
    reactor operations, P2300 schedule operation states, and non-coroutine
    callbacks share a single work_queue and Executor::post(work_item&&).

    This header has no <coroutine> dependency so non-coroutine and C++17
    translation units can include it directly.
*/

namespace boost {
namespace capy {

struct frame_cb;
struct work_node;
class work_item;
class work_queue;

#if defined(__clang__) && (defined(__i386__) || defined(_M_IX86))
#define BOOST_CAPY_CORO_ABI __attribute__((fastcall))
#else
#define BOOST_CAPY_CORO_ABI
#endif

/** Callback frame prefix for synthetic coroutine handles and work nodes.

    The two function pointers match the C++20 coroutine frame layout
    used by MSVC, GCC, and Clang. Coroutine-aware code can convert a
    `frame_cb` into a `std::coroutine_handle<>` via
    @ref to_coroutine_handle in `<boost/capy/ex/coro_chain.hpp>`.

    @see @ref work_node, @ref work_item, @ref root_work_base
*/
struct frame_cb
{
    /// Function invoked when the work item or synthetic handle is resumed.
    void (BOOST_CAPY_CORO_ABI *resume)(frame_cb*) = nullptr;

    /// Function invoked when the work item or synthetic handle is destroyed.
    void (BOOST_CAPY_CORO_ABI *destroy)(frame_cb*) = nullptr;
};

/** Intrusive base node for objects submitted to an executor or `work_queue`.

    Derive custom operations, sentinels, P2300 `schedule` operation states,
    or callback nodes from `work_node` to post them to any @ref Executor
    or enqueue them in a @ref work_queue.

    When owned by a @ref work_item or @ref work_queue, both `resume`
    and `destroy` must be non-null, `destroy` must not throw, and the
    node must have no other owner or active queue link when enqueued.
    Sentinels needing no cleanup may install no-op `resume` and
    `destroy` hooks.

    @see @ref frame_cb, @ref work_item, @ref work_queue, @ref chain_state
*/
struct work_node : frame_cb
{
    /// Intrusive next-pointer used by `work_queue`.
    work_node* next = nullptr;
};

/** Own any `work_node` through an 8-byte move-only RAII handle.

    A `work_item` represents unique ownership of a `work_node` - a
    coroutine chain (`chain_state`), a native reactor operation, a
    P2300 `schedule` operation state, or a callback node. Calling
    @ref resume or `operator()` consumes ownership and invokes
    `node->resume(node)`. Destroying a non-empty `work_item` or calling
    @ref reset consumes ownership and invokes `node->destroy(node)`.

    @par Thread Safety
    Distinct objects: Safe.
    Shared objects: Unsafe.

    @see @ref work_node, @ref work_queue, @ref coro_chain, @ref Executor
*/
class [[nodiscard]] work_item
{
protected:
    /// Pointer to the owned work node, or `nullptr` if empty.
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
            work_item old(std::move(*this));
            node_ = std::exchange(other.node_, nullptr);
        }
        return *this;
    }

    /// Destroy the handle, destroying or unwinding any still-held work node.
    ~work_item()
    {
        reset();
    }

    /// Copy construction is disabled.
    work_item(work_item const&) = delete;

    /// Copy assignment is disabled.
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

        Allows `work_item` to be submitted directly to foreign move-only
        callable queues such as `boost::asio::post`.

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

    Links @ref work_item instances (including @ref coro_chain and custom
    @ref work_node operations) in a single ordered queue through
    `work_node::next`. Destroying a non-empty `work_queue` pops and resets
    every remaining item through `~work_item()`.

    @par Thread Safety
    Distinct objects: Safe.
    Shared objects: Unsafe (caller must synchronize access).

    @par Example
    @par !example example

    @see @ref work_item, @ref work_node, @ref coro_chain
*/
class work_queue
{
    work_node* head_ = nullptr;
    work_node* tail_ = nullptr;

    void push_node(work_node* n) noexcept
    {
        if(!n)
            return;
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

    /// Copy construction is disabled.
    work_queue(work_queue const&) = delete;

    /// Copy assignment is disabled.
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

    /** Enqueue a `work_node` at the back of the queue.

        @pre `!node || (node->resume && node->destroy)` and `node->destroy` does not throw.
        @param node The work node to enqueue; ownership is transferred into the queue.
    */
    void push(work_node* node) noexcept
    {
        push_node(node);
    }

    /** Re-insert a `work_item` at the front of the queue.

        If `w` is empty, this call has no effect.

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

#endif
