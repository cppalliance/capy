//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Reference examples for boost::capy::run_sync, injected into its documentation by
// doc/addons/extensions/reference-snippets.lua. Declared in:
//   include/boost/capy/ex/run_sync.hpp
//
// The tagged regions are what the reference renders; the includes,
// suppressions and namespaces around them are scaffolding. Each region gets
// its own namespace so that examples which reuse a name still compile.

#include "../doc_warnings.hpp"

#include <boost/capy.hpp>

#include <cassert>
#include <memory>
#include <memory_resource>
#include <stop_token>
#include <string>

namespace capy = boost::capy;

namespace {

namespace ex_1 {
// tag::example_1[]
capy::task<int> compute()
{
    int a = co_await capy::immediate<int>{20};
    int b = co_await capy::immediate<int>{22};
    co_return a + b;
}

void example()
{
    int total = capy::run_sync()(compute());
    assert(total == 42);
}
// end::example_1[]
} // namespace ex_1

namespace ex_2 {
// tag::example_2[]
capy::task<bool> was_stopped()
{
    auto st = co_await capy::this_coro::stop_token;
    co_return st.stop_requested();
}

void example()
{
    std::stop_source src;
    src.request_stop();
    bool stopped = capy::run_sync(src.get_token())(was_stopped());
    assert(stopped);
}
// end::example_2[]
} // namespace ex_2

namespace ex_3 {
// tag::example_3[]
capy::task<std::string> greeting()
{
    co_return "hello";
}

void example()
{
    std::pmr::monotonic_buffer_resource arena(1024);
    std::string s = capy::run_sync(&arena)(greeting());
    assert(s == "hello");
}
// end::example_3[]
} // namespace ex_3

namespace ex_4 {
// tag::example_4[]
capy::task<int> answer()
{
    co_return 42;
}

void example()
{
    int v = capy::run_sync(std::allocator<std::byte>{})(answer());
    assert(v == 42);
}
// end::example_4[]
} // namespace ex_4

} // namespace
