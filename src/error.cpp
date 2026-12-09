//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#include <boost/capy/error.hpp>
#include <boost/capy/cond.hpp>

#include <new>
#include <string>
#include <system_error>

namespace boost {
namespace capy {

namespace detail {

namespace {

struct error_cat_type final
    : std::error_category
{
    const char* name() const noexcept override
    {
        return "boost.capy";
    }

    std::string message(int code) const override
    {
        switch(static_cast<error>(code))
        {
        case error::eof: return "eof";
        case error::canceled: return "operation canceled";
        case error::test_failure: return "test failure";
        case error::stream_truncated: return "stream truncated";
        case error::timeout: return "timeout";
        case error::async_not_supported: return "async operation not supported";
        default:
            return "unknown";
        }
    }

    // Map each capy error code to its canonical portable condition.
    // canceled, timeout, and async_not_supported have standard equivalents,
    // so they map to the generic conditions rather than capy's own cond
    // enumerators; this is what lets, e.g., error::canceled compare equal
    // to std::errc::operation_canceled and error::async_not_supported
    // default to std::errc::operation_not_supported.
    std::error_condition default_error_condition(int code) const noexcept override
    {
        switch(static_cast<error>(code))
        {
        case error::eof:                 return make_error_condition(cond::eof);
        case error::canceled:            return std::make_error_condition(std::errc::operation_canceled);
        case error::stream_truncated:    return make_error_condition(cond::stream_truncated);
        case error::timeout:             return std::make_error_condition(std::errc::timed_out);
        case error::async_not_supported: return std::make_error_condition(std::errc::operation_not_supported);
        case error::test_failure:
        default:                         return std::error_condition(code, *this);
        }
    }

    using std::error_category::equivalent;

    // On platforms where EOPNOTSUPP and ENOTSUP have distinct values
    // (such as Windows and macOS), also match std::errc::not_supported.
    bool equivalent(
        int code,
        std::error_condition const& condition) const noexcept override
    {
        if(static_cast<error>(code) == error::async_not_supported &&
            condition == std::make_error_condition(std::errc::not_supported))
            return true;
        return default_error_condition(code) == condition;
    }
};

} // namespace

std::error_category const&
error_cat() noexcept
{
    alignas(error_cat_type) static unsigned char buf[sizeof(error_cat_type)];
    static error_cat_type const* const p = ::new(buf) error_cat_type();
    return *p;
}

} // detail

} // capy
} // boost
