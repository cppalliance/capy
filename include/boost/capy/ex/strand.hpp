//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_EX_STRAND_HPP
#define BOOST_CAPY_EX_STRAND_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/ex/detail/strand_service.hpp>
#if BOOST_CAPY_HAS_COROUTINES
# include <boost/capy/ex/coro_chain.hpp>
# include <coroutine>
#endif

#include <type_traits>
#include <utility>

namespace boost {
namespace capy {

/** Provides serialized execution for any executor type.

    A strand wraps an inner executor and ensures that work items
    and coroutines submitted through it never run concurrently. At
    most one work item or coroutine executes at a time within a
    strand, even when the underlying executor runs on multiple
    threads.

    Strands are lightweight handles that can be copied freely.
    Copies share the same internal serialization state, so
    work submitted through any copy is serialized with respect
    to all other copies.

    @par Invariant
    Work items and coroutines executed through a strand shall not run concurrently.

    @par Executor Concept
    This class satisfies the `Executor` concept, providing:
    - `context()` returns the underlying execution context.
    - `on_work_started()` and `on_work_finished()` track work.
    - `dispatch(coro_chain&&)` may resume inline when already in this strand.
    - `post(work_item&&)` always queues for later execution.

    @pre A strand holds only a non-owning reference to its inner executor's
    execution context (for example a `thread_pool`). That context must
    outlive every post() and dispatch() call; posting or dispatching
    concurrently with, or after, the context's destruction is undefined
    behavior. To guarantee this, submit work through @ref run_async or
    @ref run. Their operations are work-tracked, so the context's
    `join()` waits for them. Call `join()` on the context before
    destroying it, rather than posting to a strand from an external
    thread the context does not track. Destroying the strand handle
    itself is always safe, including after the context is
    destroyed.

    Work items queued on the strand when its context shuts down are
    reset via @ref work_item::reset rather than resumed (unwinding any
    queued coroutine chains).

    @par Thread Safety
    Distinct objects: Safe.
    Shared objects: Safe.

    @par Example
    @par !example example


    @tparam Ex The type of the underlying executor. Must
        satisfy the `Executor` concept.

    @see @ref Executor
*/
BOOST_CAPY_MSVC_WARNING_PUSH
BOOST_CAPY_MSVC_WARNING_DISABLE(4324)
template<typename Ex>
class strand
{
    detail::strand_impl* impl_;
    Ex ex_;

    friend struct strand_test;

public:
    /// Names the executor type this `strand<Ex>` wraps.
    using inner_executor_type = Ex;

    /** Construct a strand for the specified executor.

        Allocates a fresh strand implementation from the service
        associated with the executor's context.

        @throws std::bad_alloc If allocation fails.

        @param ex The inner executor to wrap. Coroutines are
            ultimately dispatched through this executor.

        @note This constructor is disabled if the argument is a
            strand type, to prevent strand-of-strand wrapping.
    */
    template<typename Ex1,
        typename = std::enable_if_t<
            !std::is_same_v<std::decay_t<Ex1>, strand> &&
            !detail::is_strand<std::decay_t<Ex1>>::value &&
            std::is_convertible_v<Ex1, Ex>>>
    explicit
    strand(Ex1&& ex)
        : impl_(nullptr)
        , ex_(std::forward<Ex1>(ex))
    {
        impl_ = detail::get_strand_service(ex_.context())
            .create_implementation(&ex_, detail::strand_executor_ops_for<Ex>);
    }

    /** Destroy this strand handle, releasing its shared implementation reference. */
    ~strand()
    {
        if(impl_)
            detail::strand_impl_release(impl_);
    }

    /** Construct a copy.

        Creates a strand that shares serialization state with
        the original. Coroutines dispatched through either strand
        are serialized with respect to each other.

        @param other The strand to copy.
    */
    strand(strand const& other) noexcept
        : impl_(other.impl_)
        , ex_(other.ex_)
    {
        if(impl_)
            detail::strand_impl_add_ref(impl_);
    }

    /** Construct by moving.

        @param other The strand to move from.

        @note A moved-from strand is only safe to destroy
            or reassign.
    */
    strand(strand&& other) noexcept
        : impl_(std::exchange(other.impl_, nullptr))
        , ex_(std::move(other.ex_))
    {
    }

    /** Assign by copying.

        Shares serialization state with `other`, as the copy
        constructor does.

        @param other The strand to copy.

        @return A reference to `*this`.
    */
    strand& operator=(strand const& other)
    {
        if(this != &other)
        {
            auto* old = impl_;
            if(other.impl_)
                detail::strand_impl_add_ref(other.impl_);
            try
            {
                ex_ = other.ex_;
            }
            catch(...)
            {
                if(other.impl_)
                    detail::strand_impl_release(other.impl_);
                throw;
            }
            impl_ = other.impl_;
            if(old)
                detail::strand_impl_release(old);
        }
        return *this;
    }

    /** Assign by moving.

        @param other The strand to move from.

        @return A reference to `*this`.

        @note A moved-from strand is only safe to destroy
            or reassign.
    */
    strand& operator=(strand&& other) noexcept
    {
        if(this != &other)
        {
            auto* old = std::exchange(
                impl_, std::exchange(other.impl_, nullptr));
            ex_ = std::move(other.ex_);
            if(old)
                detail::strand_impl_release(old);
        }
        return *this;
    }

    /** Return the underlying executor.

        @return A const reference to the inner executor.
    */
    Ex const&
    get_inner_executor() const noexcept
    {
        return ex_;
    }

    /** Return the underlying execution context.

        @return A reference to the execution context associated
            with the inner executor.
    */
    auto&
    context() const noexcept
    {
        return ex_.context();
    }

    /** Notify that work has started.

        Delegates to the inner executor's `on_work_started()`. For a
        `thread_pool` inner executor, this increments the count that
        `join()` blocks on.
    */
    void
    on_work_started() const noexcept
    {
        ex_.on_work_started();
    }

    /** Notify that work has finished.

        Delegates to the inner executor's `on_work_finished()`. For a
        `thread_pool` inner executor, this decrements the count that
        `join()` blocks on.
    */
    void
    on_work_finished() const noexcept
    {
        ex_.on_work_finished();
    }

    /** Check whether the strand is running in the current thread.

        @return true if the current thread is executing a coroutine
            within this strand's dispatch loop.
    */
    bool
    running_in_this_thread() const noexcept
    {
        return detail::strand_service::running_in_this_thread(*impl_);
    }

    /** Compare two strands for equality.

        Two strands are equal if they share the same internal
        serialization state. Equal strands serialize coroutines
        with respect to each other.

        @param other The strand to compare against.
        @return true if both strands share the same implementation.
    */
    bool
    operator==(strand const& other) const noexcept
    {
        return impl_ == other.impl_;
    }

    /** Post a continuation to the strand.

        The continuation is always queued for execution, never resumed
        immediately. When the strand becomes available, queued
        work executes in FIFO order on the underlying executor.

        @pre The strand's execution context must outlive this call.
        Posting concurrently with, or after, that context's destruction
        is undefined behavior.

        @par Ordering
        Guarantees strict FIFO ordering relative to other post() calls.
        Use this instead of dispatch() when ordering matters.

        @par Exception Safety
        If this throws, `w` is not queued and the caller still holds it.

        @throws Any exception thrown by the inner executor's `post`.

        @param w The work item to post; ownership is transferred
            into the strand on success, and retained by the caller if
            submission throws.
    */
    void
    post(work_item&& w) const
    {
        detail::strand_service::post(*impl_, std::move(w));
    }

#if BOOST_CAPY_HAS_COROUTINES
    /** Dispatch a continuation through the strand.

        Returns a handle for symmetric transfer. If the calling
        thread is already executing within this strand, returns the
        leaf handle. Otherwise, the chain is queued and
        `std::noop_coroutine()` is returned.

        @pre The strand's execution context must outlive this call.
        Dispatching concurrently with, or after, that context's
        destruction is undefined behavior.

        @par Ordering
        Callers requiring strict FIFO ordering should use post()
        instead, which always queues the work item.

        @par Exception Safety
        If this throws, `c` is not queued and the caller still holds it.

        @throws Any exception thrown by the inner executor's `post`.

        @param c The chain to dispatch.

        @return The leaf handle for symmetric transfer when already in
            this strand, or `std::noop_coroutine()` otherwise.
    */
    std::coroutine_handle<>
    dispatch(coro_chain&& c) const
    {
        return detail::strand_service::dispatch(*impl_, std::move(c));
    }
#endif
};
BOOST_CAPY_MSVC_WARNING_POP

/** Deduce the executor type from the constructor argument.

    @tparam Ex The wrapped executor type.
*/
template<typename Ex>
strand(Ex) -> strand<Ex>;

} // namespace capy
} // namespace boost

#endif
