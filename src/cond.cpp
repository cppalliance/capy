//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#include <boost/capy/cond.hpp>
#include <boost/capy/error.hpp>

#include <new>
#include <string>
#include <system_error>

namespace boost {
namespace capy {

namespace detail {

namespace {

struct cond_cat_type final
    : std::error_category
{
    const char* name() const noexcept override
    {
        return "boost.capy";
    }

    std::string message(int code) const override
    {
        switch(static_cast<cond>(code))
        {
        case cond::eof: return "end of file";
        case cond::canceled: return "operation canceled";
        case cond::stream_truncated: return "stream truncated";
        case cond::timeout: return "operation timed out";
        default:
            return "unknown";
        }
    }

    bool equivalent(
        std::error_code const& ec,
        int condition) const noexcept override
    {
        switch(static_cast<cond>(condition))
        {
        case cond::eof:
            return ec == capy::error::eof;

        case cond::canceled:
            if(ec == capy::error::canceled)
                return true;
            if(ec == std::errc::operation_canceled)
                return true;
            return false;

        case cond::stream_truncated:
            return ec == capy::error::stream_truncated;

        case cond::timeout:
            if(ec == capy::error::timeout)
                return true;
            if(ec == std::errc::timed_out)
                return true;
            return false;

        default:
            return false;
        }
    }
};

} // namespace

std::error_category const&
cond_cat() noexcept
{
    alignas(cond_cat_type) static unsigned char buf[sizeof(cond_cat_type)];
    static cond_cat_type const* const p = ::new(buf) cond_cat_type();
    return *p;
}

} // detail

} // capy
} // boost
