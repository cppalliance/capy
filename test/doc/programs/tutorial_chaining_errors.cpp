//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Full program shown in pages/2.tutorials/2b.chaining-and-errors.adoc.

// GCC gives a false positive -Wmaybe-uninitialized on structured bindings
// via the tuple protocol inside coroutine frames.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif

// tag::full[]
#include <boost/capy.hpp>
#include <array>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

namespace capy = boost::capy;

// tag::child_task[]
capy::task<int> parse_port(std::string_view text)
{
    co_return std::stoi(std::string(text));
}
// end::child_task[]

// tag::produce_results[]
capy::task<capy::results<std::string>> read_config(std::string_view key)
{
    if (key == "empty")
        co_return {capy::error::eof, {}};
    if (key == "missing")
        co_return {std::make_error_code(std::errc::no_such_file_or_directory), {}};
    if (key == "corrupt")
        throw std::runtime_error("corrupt configuration store");
    co_return {std::error_code{}, "8080"};
}
// end::produce_results[]

// tag::consume_results[]
capy::task<capy::results<int>> load_port(std::string_view key)
{
    auto [ec, raw] = co_await read_config(key);
    if (ec == capy::cond::eof)
    {
        std::cout << "[" << key << "] end of config; using default 80\n";
        co_return {std::error_code{}, 80};
    }
    if (ec)
        co_return {ec, 0};

    int port = co_await parse_port(raw);
    co_return {std::error_code{}, port};
}
// end::consume_results[]

// tag::handle_both[]
capy::task<> check_config(std::string_view key)
{
    try
    {
        auto [ec, port] = co_await load_port(key);
        if (ec == std::errc::no_such_file_or_directory)
            std::cout << "[" << key << "] not configured\n";
        else if (ec)
            std::cout << "[" << key << "] error: " << ec.message() << "\n";
        else
            std::cout << "[" << key << "] port = " << port << "\n";
    }
    catch (std::exception const& e)
    {
        std::cout << "[" << key << "] exception: " << e.what() << "\n";
    }
}

capy::task<> inspect_configs()
{
    static constexpr std::array<std::string_view, 4> keys{
        "port", "empty", "missing", "corrupt"};
    for (std::string_view key : keys)
        co_await check_config(key);
}
// end::handle_both[]

int main()
{
    capy::thread_pool pool(1);
    capy::run_async(pool.get_executor())(inspect_configs());
    pool.join();
    return 0;
}
// end::full[]
