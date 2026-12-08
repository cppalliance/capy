//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_EX_DETAIL_STRAND_SERVICE_HPP
#define BOOST_CAPY_EX_DETAIL_STRAND_SERVICE_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/work.hpp>
#if BOOST_CAPY_HAS_COROUTINES
# include <boost/capy/ex/coro_chain.hpp>
# include <coroutine>
#endif

#include <cstddef>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

/*
    Inner-executor ownership policy for strand_impl:

    A strand_impl outlives transient strand<Ex> handles whenever an
    invoker_node is in flight on the inner executor. To let bounded
    invoker turns repost themselves after all strand<Ex> handles are
    destroyed, strand_impl owns a copy of Ex initialized through
    strand_executor_ops:
    - Executors up to strand_sbo_size (4 pointers) and strand_sbo_align
      with nothrow copy construction live inline in strand_impl::ex_sbo_
      and are destroyed in place via std::destroy_at in ~strand_impl().
    - Larger, overaligned, or potentially-throwing executors allocate on
      the heap in init and are deleted in ~strand_impl().
    - post() copies the stored Ex into a stack local before calling
      ex.post(std::move(w)), satisfying Executor's single-object
      submission rule even if a worker drains and unlocks the strand
      before the outer post() call returns.
*/

namespace boost {
namespace capy {

template<typename Executor> class strand;

namespace detail {

struct strand_impl;

template<typename T>
struct is_strand : std::false_type {};

template<typename E>
struct is_strand<strand<E>> : std::true_type {};

inline constexpr std::size_t strand_sbo_size = 4 * sizeof(void*);
inline constexpr std::size_t strand_sbo_align = alignof(std::max_align_t);

struct strand_executor_ops
{
    void (*init)(void const* src, void* sbo, void*& ptr);
    void (*post)(void const* ptr, work_item&& w);
    void (*destroy)(void* ptr) noexcept;
};

template<class Ex>
inline constexpr bool strand_fits_sbo_v =
    sizeof(Ex) <= strand_sbo_size &&
    alignof(Ex) <= strand_sbo_align &&
    std::is_nothrow_copy_constructible_v<Ex>;

template<class Ex>
struct strand_executor_ops_impl
{
    static void init(
        void const* src,
        [[maybe_unused]] void* sbo,
        void*& ptr)
    {
        auto const& ex = *static_cast<Ex const*>(src);
        if constexpr(strand_fits_sbo_v<Ex>)
            ptr = ::new(sbo) Ex(ex);
        else
        {
            (void)sbo;
            ptr = new Ex(ex);
        }
    }

    static void post(void const* ptr, work_item&& w)
    {
        Ex ex(*static_cast<Ex const*>(ptr));
        ex.post(std::move(w));
    }

    static void destroy(void* ptr) noexcept
    {
        if constexpr(strand_fits_sbo_v<Ex>)
            std::destroy_at(static_cast<Ex*>(ptr));
        else
            delete static_cast<Ex*>(ptr);
    }
};

template<class Ex>
inline constexpr strand_executor_ops strand_executor_ops_for = {
    &strand_executor_ops_impl<Ex>::init,
    &strand_executor_ops_impl<Ex>::post,
    &strand_executor_ops_impl<Ex>::destroy
};

/** Increment the intrusive reference count of a `strand_impl`. */
BOOST_CAPY_DECL
void
strand_impl_add_ref(strand_impl* impl) noexcept;

/** Decrement the intrusive reference count of a `strand_impl`, deleting it at zero. */
BOOST_CAPY_DECL
void
strand_impl_release(strand_impl* impl) noexcept;

/** Service that manages strand implementations.

    Allocates one `strand_impl` per strand.

    @par Thread Safety
    The service operations are thread-safe.
*/
class BOOST_CAPY_DECL strand_service
    : public execution_context::service
{
public:
    /** Destructor.
    */
    virtual ~strand_service();

    /** Allocate a new strand implementation.

        Each call returns a fresh `strand_impl` with an initial
        intrusive reference count of one.

        @return Pointer to the new `strand_impl`.
    */
    virtual strand_impl*
    create_implementation(
        void const* ex,
        strand_executor_ops const& ops) = 0;

    /** Check if THIS thread is currently executing in the strand. */
    static bool
    running_in_this_thread(strand_impl& impl) noexcept;

#if BOOST_CAPY_HAS_COROUTINES
    /** Dispatch through strand; returns handle for symmetric transfer. */
    static std::coroutine_handle<>
    dispatch(
        strand_impl& impl,
        coro_chain&& c)
    {
        if(running_in_this_thread(impl))
            return c.release_handle();
        post(impl, std::move(c));
        return std::noop_coroutine();
    }
#endif

    /** Post to strand queue. */
    static void
    post(
        strand_impl& impl,
        work_item&& w);

protected:
    strand_service();
};

/** Return a reference to the strand service, creating it if needed.

    @param ctx The execution context.
    @return Reference to the strand service.
*/
BOOST_CAPY_DECL
strand_service&
get_strand_service(execution_context& ctx);

} // namespace detail
} // namespace capy
} // namespace boost

#endif
