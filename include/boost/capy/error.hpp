//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_ERROR_HPP
#define BOOST_CAPY_ERROR_HPP

#include <boost/capy/detail/config.hpp>
#include <system_error>
#include <type_traits>

namespace boost {
namespace capy {

/** Error codes reported by capy algorithms and I/O operations.

    Capy algorithms and I/O operations produce these codes in the
    `"boost.capy"` error category.

    @warning Callers must never compare received `error_code` values
    directly against this enum. Always compare against the portable
    @ref cond error conditions or standard `std::errc` conditions
    instead. These enum values are implementation details subject to
    change. The exception is `test_failure`, which has no condition
    equivalent and is compared directly.

    @see @ref cond, @ref make_error_code
*/
enum class error
{
    /// End-of-stream reached. Compare with `cond::eof`.
    eof = 1,

    /// Operation was canceled. Compare with `cond::canceled`.
    canceled,

    /// Internal test assertion failed.
    test_failure,

    /// Peer closed connection without proper TLS shutdown.
    /// Compare with `cond::stream_truncated`.
    stream_truncated,

    /// Operation timed out. Compare with `cond::timeout`.
    timeout,

    /// Asynchronous operation attempted on a synchronous context.
    /// Compare with `std::errc::operation_not_supported` or
    /// `std::errc::not_supported`.
    async_not_supported
};

} // capy
} // boost

namespace std {
template<>
struct is_error_code_enum<
    ::boost::capy::error>
    : std::true_type {};
} // std

namespace boost {
namespace capy {

namespace detail {

BOOST_CAPY_DECL
std::error_category const&
error_cat() noexcept;

} // detail

/** Return a `std::error_code` from an @ref error value.

    This function does not throw.

    @param ev The library error value.

    @return A `std::error_code` holding `ev` in the library's
        error category.

    @see @ref error
*/
inline
std::error_code
make_error_code(
    error ev) noexcept
{
    return std::error_code{
        static_cast<std::underlying_type<
            error>::type>(ev),
        detail::error_cat()};
}

} // capy
} // boost

#endif
