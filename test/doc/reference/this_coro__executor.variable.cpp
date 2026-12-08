//
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Reference examples for boost::capy::this_coro::executor, injected into its documentation by
// doc/addons/extensions/reference-snippets.lua. Declared in:
//   include/boost/capy/ex/this_coro.hpp
//
// The tagged regions are what the reference renders; the includes,
// suppressions and namespaces around them are scaffolding. Each region gets
// its own namespace so that examples which reuse a name still compile.

#include "../doc_warnings.hpp"

#include <boost/capy.hpp>

#include <cassert>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace capy = boost::capy;

namespace {

namespace ex_1 {
// tag::example[]
capy::task<> background_job()
{
    co_return;
}

// Pass an owning executor (concrete executor or any_executor built from
// one) when spawning a detached child that can outlive the parent.
capy::task<> spawn_with_owned_executor(capy::any_executor owned_ex)
{
    capy::run_async(owned_ex)(background_job());
    co_return;
}

// Or recover a copy of the concrete executor via target<T>() when T is known:
capy::task<> spawn_on_known_pool()
{
    capy::executor_ref ex = co_await capy::this_coro::executor;
    if(auto* pool_ex = ex.target<capy::thread_pool::executor_type>())
        capy::run_async(*pool_ex)(background_job());
}
// end::example[]
} // namespace ex_1

} // namespace
