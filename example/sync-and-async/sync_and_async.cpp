//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// tag::full[]
#include <boost/capy.hpp>

#include <cassert>
#include <cctype>
#include <coroutine>
#include <cstddef>
#include <iostream>
#include <string>
#include <string_view>

namespace capy = boost::capy;

//----------------------------------------------------------
//
// Part 1: One compiled protocol coroutine over any_stream&
//
//----------------------------------------------------------

// tag::protocol[]
// Sends a line and reads back one newline-terminated reply.
// Written once against any_stream&; works identically under
// run_sync() and run_async(ex).
capy::task<capy::results<std::string>>
exchange_line(capy::any_stream& stream, std::string_view request)
{
    auto [wec, wn] = co_await capy::write(
        stream, capy::make_buffer(request.data(), request.size()));
    if(wec)
        co_return {wec, {}};

    std::string reply;
    char ch = '\0';
    for(;;)
    {
        auto [rec, rn] = co_await stream.read_some(
            capy::mutable_buffer(&ch, 1));
        if(rn > 0)
        {
            if(ch == '\n')
                break;
            reply.push_back(ch);
        }
        if(rec)
            co_return {rec, std::move(reply)};
    }
    co_return {std::error_code{}, std::move(reply)};
}
// end::protocol[]

// Synchronous transport: converts written bytes to uppercase
// in memory and returns capy::immediate so await_ready() is
// always true and the coroutine never suspends.
// tag::sync_transport[]
struct sync_upper_transport
{
    std::string inbox_;
    std::size_t pos_ = 0;

    template<capy::ConstBufferSequence CB>
    capy::immediate<capy::results<std::size_t>>
    write_some(CB const& buffers)
    {
        std::size_t total = 0;
        auto const end = capy::buffer_sequence_end(buffers);
        for(auto it = capy::buffer_sequence_begin(buffers); it != end; ++it)
        {
            capy::const_buffer b(*it);
            auto const* p = static_cast<char const*>(b.data());
            for(std::size_t i = 0; i < b.size(); ++i)
                inbox_.push_back(static_cast<char>(
                    std::toupper(static_cast<unsigned char>(p[i]))));
            total += b.size();
        }
        return capy::ready(total);
    }

    template<capy::MutableBufferSequence MB>
    capy::immediate<capy::results<std::size_t>>
    read_some(MB const& buffers)
    {
        if(capy::buffers_empty(buffers))
            return capy::ready(std::size_t{0});
        if(pos_ >= inbox_.size())
            return capy::ready(capy::error::eof, std::size_t{0});
        auto src = capy::make_buffer(
            inbox_.data() + pos_, inbox_.size() - pos_);
        std::size_t const n = capy::buffer_copy(buffers, src);
        pos_ += n;
        return capy::ready(n);
    }
};
// end::sync_transport[]

// Asynchronous transport: posts every completion onto the
// awaiting coroutine's executor, modeling non-blocking I/O.
struct async_upper_transport
{
    std::string inbox_;
    std::size_t pos_ = 0;

    template<capy::ConstBufferSequence CB>
    auto write_some(CB buffers)
    {
        struct awaitable
        {
            async_upper_transport* self_;
            CB buffers_;
            std::size_t n_ = 0;

            bool await_ready() const noexcept { return false; }

            std::coroutine_handle<>
            await_suspend(
                std::coroutine_handle<> h,
                capy::await_context const* env)
            {
                auto const end = capy::buffer_sequence_end(buffers_);
                for(auto it = capy::buffer_sequence_begin(buffers_);
                    it != end; ++it)
                {
                    capy::const_buffer b(*it);
                    auto const* p = static_cast<char const*>(b.data());
                    for(std::size_t i = 0; i < b.size(); ++i)
                        self_->inbox_.push_back(static_cast<char>(
                            std::toupper(static_cast<unsigned char>(p[i]))));
                    n_ += b.size();
                }
                env->executor.post(env->park(h));
                return std::noop_coroutine();
            }

            capy::results<std::size_t> await_resume() const noexcept
            {
                return {std::error_code{}, n_};
            }
        };
        return awaitable{this, std::move(buffers)};
    }

    template<capy::MutableBufferSequence MB>
    auto read_some(MB buffers)
    {
        struct awaitable
        {
            async_upper_transport* self_;
            MB buffers_;
            std::error_code ec_{};
            std::size_t n_ = 0;

            bool await_ready() const noexcept { return false; }

            std::coroutine_handle<>
            await_suspend(
                std::coroutine_handle<> h,
                capy::await_context const* env)
            {
                if(!capy::buffers_empty(buffers_))
                {
                    if(self_->pos_ >= self_->inbox_.size())
                    {
                        ec_ = capy::error::eof;
                    }
                    else
                    {
                        auto src = capy::make_buffer(
                            self_->inbox_.data() + self_->pos_,
                            self_->inbox_.size() - self_->pos_);
                        n_ = capy::buffer_copy(buffers_, src);
                        self_->pos_ += n_;
                    }
                }
                env->executor.post(env->park(h));
                return std::noop_coroutine();
            }

            capy::results<std::size_t> await_resume() const noexcept
            {
                return {ec_, n_};
            }
        };
        return awaitable{this, std::move(buffers)};
    }
};

//----------------------------------------------------------
//
// Part 2: Adapting a void synchronous sink with immediate<void>
//
//----------------------------------------------------------

// tag::sync_sink[]
struct sync_sink
{
    std::string output;
    int flushes = 0;

    void write(std::string_view sv) { output.append(sv); }
    void flush() { ++flushes; }
};

struct async_over_sync_sink
{
    sync_sink* sink_;

    capy::immediate<void> write(std::string_view sv)
    {
        sink_->write(sv);
        return {};
    }

    capy::immediate<void> flush()
    {
        sink_->flush();
        return {};
    }
};

template<class Sink>
capy::task<void> render_greeting(Sink& sink, std::string_view name)
{
    co_await sink.write("Hello, ");
    co_await sink.write(name);
    co_await sink.write("!\n");
    co_await sink.flush();
}
// end::sync_sink[]

int main()
{
    // 1. Run exchange_line synchronously on the calling stack
    // tag::call_sync[]
    sync_upper_transport sync_transport;
    capy::any_stream sync_stream(&sync_transport);

    auto [sync_ec, sync_reply] =
        capy::run_sync()(exchange_line(sync_stream, "hello capy\n"));
    assert(!sync_ec);
    assert(sync_reply == "HELLO CAPY");
    if(sync_ec || sync_reply != "HELLO CAPY")
        return 1;
    // end::call_sync[]
    std::cout << "run_sync reply:  " << sync_reply << "\n";

    // 2. Run the exact same exchange_line asynchronously on a thread_pool
    // tag::call_async[]
    capy::thread_pool pool(1);
    async_upper_transport async_transport;
    capy::any_stream async_stream(&async_transport);

    std::error_code async_ec;
    std::string async_reply;
    capy::run_async(
        pool.get_executor(),
        [&](capy::results<std::string> r) {
            async_ec = std::get<0>(r);
            async_reply = std::move(std::get<1>(r));
        })(exchange_line(async_stream, "hello capy\n"));
    pool.join();
    assert(!async_ec);
    assert(async_reply == "HELLO CAPY");
    if(async_ec || async_reply != "HELLO CAPY")
        return 1;
    // end::call_async[]
    std::cout << "run_async reply: " << async_reply << "\n";

    // 3. Wrap a void synchronous sink with immediate<void>
    sync_sink raw_sink;
    async_over_sync_sink adapted{&raw_sink};
    capy::run_sync()(render_greeting(adapted, "world"));
    assert(raw_sink.output == "Hello, world!\n");
    assert(raw_sink.flushes == 1);
    if(raw_sink.output != "Hello, world!\n" || raw_sink.flushes != 1)
        return 1;
    std::cout << "rendered sink:   " << raw_sink.output;

    return 0;
}
// end::full[]
