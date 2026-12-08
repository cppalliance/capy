//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_EXECUTOR_REF_HPP
#define BOOST_CAPY_EXECUTOR_REF_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/detail/type_id.hpp>
#include <boost/capy/ex/work.hpp>
#if BOOST_CAPY_HAS_CONCEPTS
# include <concepts>
#endif
#if BOOST_CAPY_HAS_COROUTINES
# include <coroutine>
#endif
#include <type_traits>
#include <utility>

namespace boost {
namespace capy {

#if BOOST_CAPY_HAS_COROUTINES
class coro_chain;
#endif
class execution_context;

namespace detail {

/** Virtual function table for type-erased executor operations. */
struct executor_vtable
{
    execution_context& (*context)(void const*) noexcept;
    void (*on_work_started)(void const*) noexcept;
    void (*on_work_finished)(void const*) noexcept;
    void (*post)(void const*, work_item&&);
#if BOOST_CAPY_HAS_COROUTINES
    std::coroutine_handle<> (*dispatch)(void const*, coro_chain&&);
#else
    void (*dispatch_slot_)(void);
#endif
    bool (*equals)(void const*, void const*) noexcept;
    detail::type_info const* type_id;
};

/** Vtable instance for a specific executor type. */
template<class Ex, bool HasCoro = static_cast<bool>(BOOST_CAPY_HAS_COROUTINES)>
inline constexpr executor_vtable vtable_for = {
    // context
    [](void const* p) noexcept -> execution_context& {
        return const_cast<Ex*>(static_cast<Ex const*>(p))->context();
    },
    // on_work_started
    [](void const* p) noexcept {
        const_cast<Ex*>(static_cast<Ex const*>(p))->on_work_started();
    },
    // on_work_finished
    [](void const* p) noexcept {
        const_cast<Ex*>(static_cast<Ex const*>(p))->on_work_finished();
    },
    // post
    [](void const* p, work_item&& w) {
        static_cast<Ex const*>(p)->post(std::move(w));
    },
    // dispatch
#if BOOST_CAPY_HAS_COROUTINES
    [](void const* p, coro_chain&& c) -> std::coroutine_handle<> {
        return static_cast<Ex const*>(p)->dispatch(std::move(c));
    },
#else
    nullptr,
#endif
    // equals
    [](void const* a, void const* b) noexcept -> bool {
        return *static_cast<Ex const*>(a) == *static_cast<Ex const*>(b);
    },
    // type_id
    &detail::type_id<Ex>()
};

} // detail

/** Forwards `dispatch`/`post`/`context` calls through a non-owning, type-erased executor pointer.

    This class provides type erasure for any executor type, enabling
    runtime polymorphism without virtual functions or allocation.
    It stores a pointer to the original executor and a pointer to a
    static vtable. Executors of different types are therefore stored
    uniformly, while satisfying the full `Executor` concept.

    @par Reference Semantics
    This class has reference semantics: it does not allocate or own
    the wrapped executor. Copy operations copy the internal
    pointers. The caller must ensure the referenced executor outlives
    all `executor_ref` instances that wrap it.

    @par Thread Safety
    The `executor_ref` itself is not thread-safe for concurrent
    modification, but its executor operations are safe to call
    concurrently if the underlying executor supports it.

    @par Executor Concept
    This class satisfies the `Executor` concept, making it usable
    anywhere a concrete executor is expected.

    @par Example
    @par !example example


    @see @ref any_executor, @ref Executor
*/
class executor_ref
{
    void const* ex_ = nullptr;
    detail::executor_vtable const* vt_ = nullptr;

public:
    /** Construct a default instance.

        Constructs an empty `executor_ref`. `operator bool()`,
        `operator==()`, and `target()` report the empty state;
        `context()`, `on_work_started()`, `on_work_finished()`,
        `dispatch()`, and `post()` are undefined behavior until an
        executor is assigned.
    */
    executor_ref() = default;

    /** Construct a copy.

        Copies the internal pointers, preserving identity.

        @param other The reference to copy.
    */
    executor_ref(executor_ref const& other) = default;

    /** Rebind to the executor `other` refers to.

        @param other The reference to copy.

        @return A reference to `*this`.
    */
    executor_ref& operator=(executor_ref const& other) = default;

#if !BOOST_CAPY_HAS_COROUTINES || !BOOST_CAPY_HAS_CONCEPTS || (defined(__GNUC__) && !defined(__clang__))
    /** Construct from any executor type.

        Captures a reference to the given executor and stores a pointer
        to the type-specific vtable. The executor must remain valid for
        the lifetime of this `executor_ref` instance.

        @note The constructor accepts a temporary executor. Binding to a
        temporary leaves a dangling reference once the full expression
        ends.

        @param ex The executor to wrap. Must satisfy the @ref Executor
                  concept. A pointer to this object is stored
                  internally; the executor must outlive this wrapper.
    */
    // GCC constraint satisfaction caching bug workaround and C++17 fallback.
    // HasCoro disambiguates C++17 and C++20 constructor symbols across TUs.
    template<class Ex,
        bool HasCoro = static_cast<bool>(BOOST_CAPY_HAS_COROUTINES),
        std::enable_if_t<!std::is_same_v<
            std::decay_t<Ex>, executor_ref>, int> = 0>
#else
    /** Construct from any executor type.

        Captures a reference to the given executor and stores a pointer
        to the type-specific vtable. The executor must remain valid for
        the lifetime of this `executor_ref` instance.

        @note The constructor accepts a temporary executor. Binding to a
        temporary leaves a dangling reference once the full expression
        ends.

        @param ex The executor to wrap. Must satisfy the @ref Executor
                  concept. A pointer to this object is stored
                  internally; the executor must outlive this wrapper.
    */
    template<class Ex>
        requires (!std::same_as<std::decay_t<Ex>, executor_ref>)
#endif
    executor_ref(Ex const& ex) noexcept
        : ex_(&ex)
        , vt_(&detail::vtable_for<Ex, static_cast<bool>(BOOST_CAPY_HAS_COROUTINES)>)
    {
    }

    /** Check whether this instance holds a valid executor.

        @return `true` if constructed with an executor, `false` if
                default-constructed.
    */
    explicit operator bool() const noexcept
    {
        return ex_ != nullptr;
    }

    /** Return a reference to the associated execution context.

        @pre This instance was constructed with a valid executor.

        @return A reference to the execution context.
    */
    execution_context& context() const noexcept
    {
        return vt_->context(ex_);
    }

    /** Inform the executor that work is beginning.

        Must be paired with a subsequent call to `on_work_finished()`.

        @pre This instance was constructed with a valid executor.
    */
    void on_work_started() const noexcept
    {
        vt_->on_work_started(ex_);
    }

    /** Inform the executor that work has completed.

        @pre A preceding call to `on_work_started()` was made.
        @pre This instance was constructed with a valid executor.
    */
    void on_work_finished() const noexcept
    {
        vt_->on_work_finished(ex_);
    }

#if BOOST_CAPY_HAS_COROUTINES
    /** Dispatch a coroutine chain through the wrapped executor.

        Forwards to the wrapped executor's `dispatch`. That executor
        consumes `c` via `c.release_handle()` to resume inline, or posts
        `std::move(c)` and returns `std::noop_coroutine()`.

        @pre This instance (and any inner @ref executor_ref or
             @ref any_executor it wraps) was constructed with a valid
             executor in a translation unit compiled with C++20
             coroutines enabled.

        @par Exception Safety
        Propagates any exception from the wrapped executor; if an
        exception is thrown, `c` remains held by the caller.

        @param c The coroutine chain to dispatch; ownership is transferred on success.

        @return A handle for symmetric transfer or `std::noop_coroutine()`.
    */
    std::coroutine_handle<> dispatch(coro_chain&& c) const
    {
        BOOST_CAPY_ASSERT(vt_ && vt_->dispatch);
        return vt_->dispatch(ex_, std::move(c));
    }
#endif

    /** Post a work item to the wrapped executor.

        Posts the work item to the executor for later execution
        and returns.

        @pre This instance was constructed with a valid executor.

        @par Exception Safety
        Propagates any exception from the wrapped executor; if an
        exception is thrown, `w` remains held by the caller.

        @param w The work item to post; ownership is transferred on success.
    */
    void post(work_item&& w) const
    {
        vt_->post(ex_, std::move(w));
    }

    /** Compare two executor references for equality.

        Two `executor_ref` instances are equal if they wrap
        executors of the same type that compare equal. Two empty
        references are equal, and so are two references to the same
        executor object.

        @param other The executor reference to compare against.

        @return `true` if both are empty or wrap equal executors of the same type.
    */
    bool operator==(executor_ref const& other) const noexcept
    {
        if (ex_ == other.ex_)
            return true;
        if (vt_ == other.vt_)
            return vt_->equals(ex_, other.ex_);
        if (!vt_ || !other.vt_) BOOST_CAPY_UNLIKELY
            return false;
        if (*vt_->type_id != *other.vt_->type_id)
            return false;
        return vt_->equals(ex_, other.ex_);
    }

    /** Return a pointer to the wrapped executor if it matches
        the requested type.

        Performs a type check against the stored executor and
        returns a typed pointer when the types match, or
        `nullptr` otherwise. Analogous to
        `std::any_cast< Executor >( &a )`. Top-level cv-qualifiers
        on `Executor` are ignored when matching.

        @tparam Executor The executor type to retrieve.

        @return A pointer to the underlying executor, or
            `nullptr` if this reference is empty or the type
            does not match.
    */
    template< typename Executor >
    const Executor* target() const noexcept
    {
        if ( vt_ && *vt_->type_id == detail::type_id< Executor >() )
           return static_cast< Executor const* >( ex_ );
        return nullptr;
    }

    /// @copydoc target() const
    template< typename Executor>
    Executor* target() noexcept
    {
        if ( vt_ && *vt_->type_id == detail::type_id< Executor >() )
           return const_cast< Executor* >(
               static_cast< Executor const* >( ex_ ));
        return nullptr;
    }
};

} // capy
} // boost

#if BOOST_CAPY_HAS_COROUTINES
# include <boost/capy/ex/coro_chain.hpp>
#endif

#endif
