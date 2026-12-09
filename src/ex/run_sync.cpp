//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#include <boost/capy/ex/run_sync.hpp>
#include <boost/capy/detail/except.hpp>
#include <boost/capy/error.hpp>

#include <utility>

/*
    Out-of-line implementation of `sync_executor`, `sync_context`, and
    `get_sync_context`.

    While `sync_context` is open, `sync_executor::post` leaves the
    caller's `work_item` untouched and throws `std::system_error` with
    `error::async_not_supported`. Once `sync_context::shutdown()` begins,
    `post` discards the `work_item` via `reset()` without throwing so
    service teardown hooks satisfy the `Executor` shutdown contract.
*/

namespace boost {
namespace capy {

void
sync_executor::post(work_item&& w) const
{
    if(ctx_->is_shutdown())
    {
        work_item local(std::move(w));
        local.reset();
        return;
    }
    detail::throw_system_error(
        make_error_code(error::async_not_supported));
}

sync_context::sync_context()
    : execution_context(this)
{
}

sync_context::~sync_context()
{
    shutdown();
    destroy();
}

sync_executor
sync_context::get_executor() const noexcept
{
    return sync_executor(*const_cast<sync_context*>(this));
}

auto
get_sync_context() -> sync_context&
{
    static sync_context ctx;
    return ctx;
}

} // namespace capy
} // namespace boost
