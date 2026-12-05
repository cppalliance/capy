//
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Reference examples for boost::capy::executor_ref, injected into its documentation by
// doc/addons/extensions/reference-snippets.lua. Declared in:
//   include/boost/capy/ex/executor_ref.hpp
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
void store_executor(capy::executor_ref ex, capy::coro_chain my_chain)
{
    if(ex)
        ex.post(std::move(my_chain));
}

void use_thread_pool(capy::thread_pool& ctx, capy::coro_chain my_chain)
{
    store_executor(ctx.get_executor(), std::move(my_chain));
}
// end::example[]
} // namespace ex_1

} // namespace
