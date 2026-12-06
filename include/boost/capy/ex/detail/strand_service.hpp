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
#include <boost/capy/ex/executor_ref.hpp>
#if BOOST_CAPY_HAS_COROUTINES
# include <boost/capy/ex/coro_chain.hpp>
# include <coroutine>
#endif

namespace boost {
namespace capy {

template<typename Executor> class strand;

namespace detail {

struct strand_impl;

template<typename T>
struct is_strand : std::false_type {};

template<typename E>
struct is_strand<strand<E>> : std::true_type {};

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
    create_implementation() = 0;

    /** Check if THIS thread is currently executing in the strand. */
    static bool
    running_in_this_thread(strand_impl& impl) noexcept;

#if BOOST_CAPY_HAS_COROUTINES
    /** Dispatch through strand; returns handle for symmetric transfer. */
    static std::coroutine_handle<>
    dispatch(
        strand_impl& impl,
        executor_ref ex,
        coro_chain&& c)
    {
        if(running_in_this_thread(impl))
            return c.release_handle();
        post(impl, ex, std::move(c));
        return std::noop_coroutine();
    }
#endif

    /** Post to strand queue. */
    static void
    post(
        strand_impl& impl,
        executor_ref ex,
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
