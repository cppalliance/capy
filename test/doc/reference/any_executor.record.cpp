//
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Reference examples for boost::capy::any_executor, injected into its documentation by
// doc/addons/extensions/reference-snippets.lua. Declared in:
//   include/boost/capy/ex/any_executor.hpp
//
// The tagged regions are what the reference renders; the includes,
// suppressions and namespaces around them are scaffolding. Each region gets
// its own namespace so that examples which reuse a name still compile.

#include "../doc_warnings.hpp"

#include <boost/capy.hpp>

#include <utility>

namespace capy = boost::capy;

namespace {

namespace ex_1 {
// tag::example[]
void dispatch_via_context(capy::thread_pool& ctx, capy::coro_chain c)
{
    capy::any_executor exec = ctx.get_executor();
    if(exec)
    {
        auto& context = exec.context();
        (void)context;
        // dispatch() may hand the leaf handle straight back for
        // symmetric transfer instead of enqueuing it, so the returned
        // handle must be resumed.
        exec.dispatch(std::move(c)).resume();
    }
}
// end::example[]
} // namespace ex_1

} // namespace
