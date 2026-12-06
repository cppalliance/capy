//
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Full program shown in pages/2.tutorials/2d.echo-with-streams.adoc.

// GCC gives a false positive -Wmaybe-uninitialized on structured bindings
// via the tuple protocol inside coroutine frames.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif

// tag::full[]
#include <boost/capy.hpp>
#include <boost/capy/test/run_blocking.hpp>
#include <boost/capy/test/stream.hpp>
#include <cstddef>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>

namespace capy = boost::capy;

// tag::echo_server[]
capy::task<capy::results<std::size_t>> echo_server(capy::any_stream& stream)
{
    char buf[16];
    std::size_t total = 0;

    for (;;)
    {
        auto [ec, n] = co_await stream.read_some(capy::make_buffer(buf));

        if (n > 0)
        {
            std::cout << "  server read " << n << " byte(s)\n";
            auto [wec, wn] = co_await capy::write(
                stream, capy::const_buffer(buf, n));
            if (wec)
                co_return {wec, total};
            total += wn;
        }

        if (ec == capy::cond::eof)
            co_return {std::error_code{}, total};

        if (ec)
            co_return {ec, total};
    }
}
// end::echo_server[]

// tag::echo_client[]
capy::task<capy::results<std::string>> echo_client(
    capy::any_stream& stream,
    std::string_view message)
{
    auto [wec, wn] = co_await capy::write(stream, capy::make_buffer(message));
    if (wec)
        co_return {wec, {}};

    std::string reply(wn, '\0');
    auto [rec, rn] = co_await capy::read(stream, capy::make_buffer(reply));
    reply.resize(rn);
    if (rec)
        co_return {rec, std::move(reply)};

    co_return {std::error_code{}, std::move(reply)};
}
// end::echo_client[]

capy::task<capy::results<std::string>> client_session(
    capy::any_stream& client,
    capy::test::stream& raw_client,
    std::string_view message)
{
    auto r = co_await echo_client(client, message);
    raw_client.close();
    co_return r;
}

// tag::session[]
capy::task<> run_echo(
    capy::any_stream& client,
    capy::any_stream& server,
    capy::test::stream& raw_client,
    std::string_view message)
{
    auto [ec, echoed, reply] = co_await capy::when_all(
        echo_server(server),
        client_session(client, raw_client, message));

    if (ec)
    {
        std::cout << "Echo failed: " << ec.message() << "\n";
        co_return;
    }

    std::cout << "Server echoed " << echoed << " byte(s)\n";
    std::cout << "Client received: " << reply << "\n";
}
// end::session[]

// tag::main[]
int main()
{
    auto [client_end, server_end] = capy::test::make_stream_pair();
    server_end.set_max_read_size(7);
    client_end.set_max_read_size(7);

    capy::any_stream client(&client_end);
    capy::any_stream server(&server_end);

    std::string_view message = "Hello, asynchronous streams!";
    capy::test::run_blocking()(
        run_echo(client, server, client_end, message));

    return 0;
}
// end::main[]
// end::full[]
