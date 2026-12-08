//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_COND_HPP
#define BOOST_CAPY_COND_HPP

#include <boost/capy/detail/config.hpp>
#include <system_error>
#include <type_traits>

namespace boost {
namespace capy {

/** Portable error conditions for capy operations.

    These are the conditions callers should compare against when
    handling errors from capy operations. Capy @ref error values
    (except `error::test_failure`) map to these conditions, as does
    any code equivalent to `std::errc::operation_canceled` (for
    example `ECANCELED`) or `std::errc::timed_out`.

    @par Example

    @par !example example


    @see @ref error, @ref make_error_condition
*/
enum class cond
{
    /** Match codes that report the end of a stream.

        An `error_code` compares equal to `eof` when the stream
        reached its natural end. Examples are a peer sending TCP
        FIN, or a file reaching EOF.
    */
    eof = 1,

    /** Match codes that report cooperative cancellation of a local operation.

        An `error_code` compares equal to `canceled` when it equals
        `error::canceled` or is equivalent to
        `std::errc::operation_canceled` (such as POSIX `ECANCELED` or
        Windows `ERROR_OPERATION_ABORTED`). When an operation is
        canceled before reaching the kernel, the library reports
        `error::canceled`; when an I/O operation is already in flight
        and a `stop_token` activates or `cancel()` is called, the
        reactor asks the operating system to cancel the operation
        (`CancelIoEx`, `IORING_OP_ASYNC_CANCEL`, etc.) and waits for
        the OS to post completion, which arrives with the platform
        cancellation code equivalent to `std::errc::operation_canceled`.
        Remote peer disconnects such as `std::errc::connection_reset`
        remain distinct transport errors.
    */
    canceled = 2,

    /** Match codes that report a truncated TLS stream.

        An `error_code` compares equal to `stream_truncated` when
        a TLS peer closed the connection without sending a proper
        shutdown alert.
    */
    stream_truncated = 3,

    /** Match codes that report a timed-out operation.

        An `error_code` compares equal to `timeout` when an
        operation exceeded its allowed duration, or when it is
        equivalent to `std::errc::timed_out`.
    */
    timeout = 4
};

} // capy
} // boost

namespace std {
template<>
struct is_error_condition_enum<
    ::boost::capy::cond>
    : std::true_type {};
} // std

namespace boost {
namespace capy {

namespace detail {

BOOST_CAPY_DECL
std::error_category const&
cond_cat() noexcept;

} // detail

/** Return a `std::error_condition` from a @ref cond value.

    This function does not throw.

    @param ev The library condition value.

    @return A `std::error_condition` holding `ev` in the library's
        condition category.

    @see @ref cond
*/
inline
std::error_condition
make_error_condition(
    cond ev) noexcept
{
    return std::error_condition{
        static_cast<std::underlying_type<
            cond>::type>(ev),
        detail::cond_cat()};
}

} // capy
} // boost

#endif
