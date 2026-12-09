//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Reference examples for boost::capy::sync_context, injected into its documentation by
// doc/addons/extensions/reference-snippets.lua. Declared in:
//   include/boost/capy/ex/run_sync.hpp
//
// The tagged regions are what the reference renders; the includes,
// suppressions and namespaces around them are scaffolding. Each region gets
// its own namespace so that examples which reuse a name still compile.

#include "../doc_warnings.hpp"

#include <boost/capy.hpp>

#include <coroutine>
#include <system_error>

namespace capy = boost::capy;

namespace {

namespace ex_1 {
// tag::example[]
struct async_only_op
{
    std::error_code ec_;

    bool await_ready() const noexcept
    {
        return false;
    }

    std::coroutine_handle<>
    await_suspend(
        std::coroutine_handle<> h,
        capy::await_context const* env)
    {
        if(env->executor.context().target<capy::sync_context>() != nullptr)
        {
            ec_ = capy::error::async_not_supported;
            return h;
        }
        // Submit to an asynchronous backend...
        return h;
    }

    capy::results<> await_resume() const noexcept
    {
        return {ec_};
    }
};
// end::example[]
} // namespace ex_1

} // namespace
