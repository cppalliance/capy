//
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Full program shown in pages/2.tutorials/2c.concurrency-and-cancellation.adoc.

// GCC gives a false positive -Wmaybe-uninitialized on structured bindings
// via the tuple protocol inside coroutine frames.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif

// tag::full[]
#include <boost/capy.hpp>
#include <boost/capy/ex/this_coro.hpp>
#include <chrono>
#include <iostream>
#include <latch>
#include <stop_token>
#include <string>
#include <thread>

namespace capy = boost::capy;

// tag::when_all_tasks[]
capy::task<capy::results<std::string>> fetch_user_name(int user_id)
{
    co_return capy::results<std::string>{
        std::error_code{}, "user-" + std::to_string(user_id)};
}

capy::task<capy::results<int>> fetch_unread_count(int user_id)
{
    co_return capy::results<int>{
        std::error_code{}, (user_id % 10) + 3};
}
// end::when_all_tasks[]

// tag::when_all_call[]
capy::task<> load_dashboard(int user_id)
{
    auto [ec, name, unread] = co_await capy::when_all(
        fetch_user_name(user_id),
        fetch_unread_count(user_id));

    if (ec)
    {
        std::cout << "Dashboard failed: " << ec.message() << "\n";
        co_return;
    }

    std::cout << "Dashboard: " << name
              << " (" << unread << " unread)\n";
}
// end::when_all_call[]

// tag::when_any_replica[]
capy::task<capy::results<std::string>> query_replica(
    std::string name, bool slow)
{
    auto token = co_await capy::this_coro::stop_token;

    if (slow)
    {
        for (int step = 0; step < 250; ++step)
        {
            if (token.stop_requested())
                co_return capy::results<std::string>{
                    capy::error::canceled, {}};

            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

    co_return capy::results<std::string>{
        std::error_code{}, std::move(name)};
}
// end::when_any_replica[]

// tag::when_any_call[]
capy::task<> race_replicas()
{
    auto result = co_await capy::when_any(
        query_replica("replica-a", false),
        query_replica("replica-b", true));

    if (result.index() == 0)
    {
        auto ec = std::get<0>(result);
        std::cout << "Both replicas failed: " << ec.message() << "\n";
        co_return;
    }

    if (result.index() == 1)
        std::cout << "Winner: " << std::get<1>(result) << "\n";
    else
        std::cout << "Winner: " << std::get<2>(result) << "\n";
}
// end::when_any_call[]

capy::task<> run_combinators()
{
    co_await load_dashboard(42);
    co_await race_replicas();
}

// tag::stop_source_task[]
capy::task<capy::results<int>> batch_process(std::latch& started)
{
    auto token = co_await capy::this_coro::stop_token;

    int completed = 0;
    for (int i = 0; i < 500; ++i)
    {
        if (i == 1)
            started.count_down();

        if (token.stop_requested())
            co_return capy::results<int>{capy::error::canceled, completed};

        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        ++completed;
    }

    co_return capy::results<int>{std::error_code{}, completed};
}
// end::stop_source_task[]

int main()
{
    capy::thread_pool pool(2);

    std::latch combinators_done(1);
    capy::run_async(
        pool.get_executor(),
        [&combinators_done]() { combinators_done.count_down(); })(
        run_combinators());
    combinators_done.wait();

    // tag::stop_source_launch[]
    std::stop_source source;
    std::latch started(1);

    capy::run_async(
        pool.get_executor(),
        source.get_token(),
        [](capy::results<int> r) {
            auto [ec, steps] = r;
            if (ec == capy::cond::canceled)
                std::cout << "Batch stopped after "
                          << steps << " step(s)\n";
            else if (ec)
                std::cout << "Batch failed: " << ec.message() << "\n";
            else
                std::cout << "Batch finished all "
                          << steps << " step(s)\n";
        })(batch_process(started));

    started.wait();
    source.request_stop();
    // end::stop_source_launch[]

    pool.join();
    return 0;
}
// end::full[]
