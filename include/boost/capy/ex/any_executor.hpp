//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_ANY_EXECUTOR_HPP
#define BOOST_CAPY_ANY_EXECUTOR_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/ex/work.hpp>
#if BOOST_CAPY_HAS_COROUTINES && BOOST_CAPY_HAS_CONCEPTS
# include <boost/capy/concept/executor.hpp>
#endif
#if BOOST_CAPY_HAS_COROUTINES
# include <boost/capy/ex/coro_chain.hpp>
# include <coroutine>
#endif
#include <boost/capy/detail/type_id.hpp>
#if BOOST_CAPY_HAS_CONCEPTS
# include <concepts>
#endif
#include <cstdlib>
#include <memory>
#include <type_traits>
#include <utility>

namespace boost {
namespace capy {

class execution_context;
template<typename> class strand;

namespace detail {

template<typename T>
struct is_strand_type : std::false_type {};

template<typename E>
struct is_strand_type<strand<E>> : std::true_type {};

} // detail

/** Forwards `dispatch`/`post`/`context` calls through a shared, type-erased executor pointer.

    This class provides type erasure for any copyable executor type
    other than a @ref strand, enabling runtime polymorphism with
    automatic memory management via shared ownership. It stores a
    shared pointer to a polymorphic wrapper, allowing executors of
    different types to be stored uniformly while satisfying the full
    @ref Executor concept. Constructing an `any_executor` from a
    `strand<E>` does not compile.

    @par Value Semantics

    This class has value semantics with shared ownership. Copy and
    move operations are cheap, copying the internal shared
    pointer. Multiple `any_executor` instances may share the same
    underlying executor. Move operations do not invalidate the
    source; there is no moved-from state.

    @par Default State

    A default-constructed `any_executor` holds no executor.
    `operator bool()`, `operator==`, and `target()` report the
    empty state. `context()`, `on_work_started()`,
    `on_work_finished()`, `dispatch()`, and `post()` are undefined
    behavior until an executor is assigned.

    @par Thread Safety

    The `any_executor` itself is thread-safe for concurrent reads.
    Concurrent modification requires external synchronization.
    Executor operations are safe to call concurrently if the
    underlying executor supports it.

    @par Executor Concept

    This class satisfies the @ref Executor concept, making it usable
    anywhere a concrete executor is expected.

    @par Example
    @par !example example


    @see @ref executor_ref, @ref Executor
*/
class any_executor
{
    struct impl_base;

    std::shared_ptr<impl_base> p_;

    struct impl_base
    {
        virtual ~impl_base() = default;
        virtual execution_context& context() const noexcept = 0;
        virtual void on_work_started() const noexcept = 0;
        virtual void on_work_finished() const noexcept = 0;
#if BOOST_CAPY_HAS_COROUTINES
        virtual std::coroutine_handle<> dispatch(coro_chain&&) const = 0;
#else
        virtual void dispatch_slot_() const noexcept
        {
            BOOST_CAPY_ASSERT(false);
            std::abort();
        }
#endif
        virtual void post(work_item&&) const = 0;
        virtual bool equals(impl_base const*) const noexcept = 0;
        virtual detail::type_info const& target_type() const noexcept = 0;
        virtual void const* target_ptr() const noexcept = 0;
    };

    template<class Ex, bool HasCoro = static_cast<bool>(BOOST_CAPY_HAS_COROUTINES)>
    struct impl final : impl_base
    {
        Ex ex_;

        template<class Ex1>
        explicit impl(Ex1&& ex)
            : ex_(std::forward<Ex1>(ex))
        {
        }

        execution_context& context() const noexcept override
        {
            return const_cast<Ex&>(ex_).context();
        }

        void on_work_started() const noexcept override
        {
            ex_.on_work_started();
        }

        void on_work_finished() const noexcept override
        {
            ex_.on_work_finished();
        }

#if BOOST_CAPY_HAS_COROUTINES
        std::coroutine_handle<> dispatch(coro_chain&& c) const override
        {
            return ex_.dispatch(std::move(c));
        }
#endif

        void post(work_item&& w) const override
        {
            ex_.post(std::move(w));
        }

        bool equals(impl_base const* other) const noexcept override
        {
            if(target_type() != other->target_type())
                return false;
            return ex_ == *static_cast<Ex const*>(other->target_ptr());
        }

        detail::type_info const& target_type() const noexcept override
        {
            return detail::type_id<Ex>();
        }

        void const* target_ptr() const noexcept override
        {
            return &ex_;
        }
    };

public:
    /** Construct a default instance.

        Constructs an empty `any_executor`. `operator bool()` reports
        the empty state; `context()`, `on_work_started()`,
        `on_work_finished()`, `dispatch()`, and `post()` are undefined
        behavior until an executor is assigned.

        @par Postconditions
        @li `!*this`
    */
    any_executor() = default;

    /** Construct a copy.

        Creates a new `any_executor` sharing ownership of the
        underlying executor with `other`.

        @par Postconditions
        @li `*this == other`

        @param other The executor to copy.
    */
    any_executor(any_executor const& other) = default;

    /** Share ownership of `other`'s executor.

        @par Postconditions
        @li `*this == other`

        @param other The executor to copy.

        @return A reference to `*this`.
    */
    any_executor& operator=(any_executor const& other) = default;

#if BOOST_CAPY_HAS_COROUTINES && BOOST_CAPY_HAS_CONCEPTS
    /** Construct from any copyable executor other than a @ref strand.

        Allocates storage for a copy of the given executor and
        stores it internally. The executor must satisfy the
        @ref Executor concept. Passing a `strand<E>` does not compile.

        @note Constructing `any_executor` from an @ref executor_ref
        (such as `co_await this_coro::executor`) stores a copy of the
        `executor_ref` pointer rather than copying the underlying
        concrete executor, so the resulting `any_executor` remains bound
        by the lifetime of that referenced executor object. Construct
        `any_executor` directly from a concrete executor (or from
        `*ex.target<T>()`) when independent shared ownership is required.

        @par Postconditions
        @li `static_cast<bool>(*this)` is `true`

        @par Exception Safety
        Strong guarantee.

        @tparam Ex A copyable type satisfying @ref Executor other than @ref strand.

        @param ex The executor to wrap. A copy is stored internally.
    */
    template<class Ex>
        requires (
            !std::same_as<std::decay_t<Ex>, any_executor> &&
            !detail::is_strand_type<std::decay_t<Ex>>::value &&
            Executor<std::decay_t<Ex>> &&
            std::copy_constructible<std::decay_t<Ex>>)
#else
    template<class Ex,
        bool HasCoro = static_cast<bool>(BOOST_CAPY_HAS_COROUTINES),
        std::enable_if_t<
            !std::is_same_v<std::decay_t<Ex>, any_executor> &&
            !detail::is_strand_type<std::decay_t<Ex>>::value &&
            std::is_copy_constructible_v<std::decay_t<Ex>>, int> = 0>
#endif
    any_executor(Ex&& ex)
        : p_(std::make_shared<impl<std::decay_t<Ex>, static_cast<bool>(BOOST_CAPY_HAS_COROUTINES)>>(std::forward<Ex>(ex)))
    {
    }

    /** Check whether this instance holds a valid executor.

        @return `true` if constructed with an executor, `false` if
                default-constructed.
    */
    explicit operator bool() const noexcept
    {
        return p_ != nullptr;
    }

    /** Return a reference to the associated execution context.

        @pre This instance holds a valid executor.

        @return A reference to the execution context.
    */
    execution_context& context() const noexcept
    {
        return p_->context();
    }

    /** Inform the executor that work is beginning.

        Must be paired with a subsequent call to `on_work_finished()`.

        @pre This instance holds a valid executor.
    */
    void on_work_started() const noexcept
    {
        p_->on_work_started();
    }

    /** Inform the executor that work has completed.

        @pre A preceding call to `on_work_started()` was made.
        @pre This instance holds a valid executor.
    */
    void on_work_finished() const noexcept
    {
        p_->on_work_finished();
    }

#if BOOST_CAPY_HAS_COROUTINES
    /** Dispatch a coroutine chain through the wrapped executor.

        Forwards to the wrapped executor's `dispatch`. That executor
        consumes `c` via `c.release_handle()` to resume inline, or posts
        `std::move(c)` and returns `std::noop_coroutine()`.

        @pre This instance (and any inner @ref executor_ref or
             @ref any_executor it wraps) holds a valid executor
             constructed in a translation unit compiled with C++20
             coroutines enabled.

        @par Exception Safety
        Propagates any exception from the wrapped executor; if an
        exception is thrown, `c` remains held by the caller.

        @param c The coroutine chain to dispatch; ownership is transferred on success.

        @return A handle for symmetric transfer or `std::noop_coroutine()`.
    */
    std::coroutine_handle<> dispatch(coro_chain&& c) const
    {
        return p_->dispatch(std::move(c));
    }
#endif

    /** Post a work item to the wrapped executor.

        Posts the work item to the executor for later execution
        and returns.

        @pre This instance holds a valid executor.

        @par Exception Safety
        Propagates any exception from the wrapped executor; if an
        exception is thrown, `w` remains held by the caller.

        @param w The work item to post; ownership is transferred on success.
    */
    void post(work_item&& w) const
    {
        p_->post(std::move(w));
    }

    /** Compare two executor wrappers for equality.

        Two `any_executor` instances are equal if they both hold
        executors of the same type that compare equal, or if both
        are empty.

        @param other The executor to compare against.

        @return `true` if both wrap equal executors of the same type,
                or both are empty.
    */
    bool operator==(any_executor const& other) const noexcept
    {
        if(!p_ && !other.p_)
            return true;
        if(!p_ || !other.p_)
            return false;
        return p_->equals(other.p_.get());
    }

    /** Return a pointer to the wrapped executor if it matches
        the requested type.

        Analogous to `std::any_cast<Ex>(&a)`. Top-level cv-qualifiers
        on `Ex` are ignored when matching.

        Copies of an `any_executor` share one stored executor, so
        every copy returns the same address. A modification made
        through the non-const overload is visible to all of them.
        Such modifications are not synchronized with concurrent use
        of any copy.

        @tparam Ex The executor type to retrieve.

        @return A pointer to the stored executor, or `nullptr` if
                this instance is empty or holds a different type.
    */
    template<class Ex>
    Ex const* target() const noexcept
    {
        if(!p_ || p_->target_type() != detail::type_id<Ex>())
            return nullptr;
        // Casting from void const* avoids naming impl<Ex>, which would
        // instantiate its overrides and reject non-executor types
        return static_cast<Ex const*>(p_->target_ptr());
    }

    /// @copydoc target() const
    template<class Ex>
    Ex* target() noexcept
    {
        if(!p_ || p_->target_type() != detail::type_id<Ex>())
            return nullptr;
        return const_cast<Ex*>(
            static_cast<Ex const*>(p_->target_ptr()));
    }
};

} // capy
} // boost

#endif
