//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/io/any_stream.hpp>

#include <boost/capy/buffers/buffer_copy.hpp>
#include <boost/capy/buffers/make_buffer.hpp>
#include <boost/capy/cond.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/test/fuse.hpp>

#include "test/unit/io/owned_parking_stream.hpp"
#include "test/unit/test_helpers.hpp"

#include <memory>
#include <string>
#include <string_view>
#include <tuple>

namespace boost {
namespace capy {

static_assert(ReadStream<any_stream>);
static_assert(WriteStream<any_stream>);
static_assert(sizeof(any_stream) == 8 * sizeof(void*));

namespace {

BOOST_CAPY_MSVC_WARNING_PUSH
BOOST_CAPY_MSVC_WARNING_DISABLE(4324) // padded due to alignas
struct alignas(64) overaligned_bi_awaitable
{
    std::uintptr_t* addr_ = nullptr;
    bool await_ready() noexcept
    {
        if(addr_)
            *addr_ = reinterpret_cast<std::uintptr_t>(this);
        return true;
    }
    std::coroutine_handle<> await_suspend(
        std::coroutine_handle<>, await_context const*) noexcept
    {
        return std::noop_coroutine();
    }
    results<std::size_t> await_resume() noexcept
    {
        return {std::error_code(), 4};
    }
};

struct alignas(64) overaligned_bi_stream
{
    std::uintptr_t* stream_addr_ = nullptr;
    std::uintptr_t* read_aw_addr_ = nullptr;
    std::uintptr_t* write_aw_addr_ = nullptr;

    overaligned_bi_awaitable read_some(MutableBufferSequence auto)
    {
        if(stream_addr_)
            *stream_addr_ = reinterpret_cast<std::uintptr_t>(this);
        return overaligned_bi_awaitable{read_aw_addr_};
    }

    overaligned_bi_awaitable write_some(ConstBufferSequence auto)
    {
        if(stream_addr_)
            *stream_addr_ = reinterpret_cast<std::uintptr_t>(this);
        return overaligned_bi_awaitable{write_aw_addr_};
    }
};
BOOST_CAPY_MSVC_WARNING_POP

// Simple bidirectional mock stream for testing any_stream
class mock_stream
{
    test::fuse& f_;
    std::string read_data_;
    std::size_t read_pos_ = 0;
    std::string write_data_;

public:
    explicit
    mock_stream(test::fuse& f) noexcept
        : f_(f)
    {
    }

    void
    provide(std::string_view sv)
    {
        read_data_.append(sv);
    }

    std::string_view
    written() const noexcept
    {
        return write_data_;
    }

    template<MutableBufferSequence MB>
    auto
    read_some(MB buffers)
    {
        struct awaitable
        {
            mock_stream* self_;
            MB buffers_;

            bool await_ready() const noexcept { return true; }

            void await_suspend(
                std::coroutine_handle<>,
                await_context const*) const noexcept
            {
            }

            results<std::size_t>
            await_resume()
            {
                auto ec = self_->f_.maybe_fail();
                if(ec)
                    return {ec, 0};

                if(self_->read_pos_ >= self_->read_data_.size())
                    return {error::eof, 0};

                std::size_t avail =
                    self_->read_data_.size() - self_->read_pos_;
                auto src = make_buffer(
                    self_->read_data_.data() + self_->read_pos_, avail);
                std::size_t const n = buffer_copy(buffers_, src);
                self_->read_pos_ += n;
                return {std::error_code(), n};
            }
        };
        return awaitable{this, buffers};
    }

    template<ConstBufferSequence CB>
    auto
    write_some(CB buffers)
    {
        struct awaitable
        {
            mock_stream* self_;
            CB buffers_;

            bool await_ready() const noexcept { return true; }

            void await_suspend(
                std::coroutine_handle<>,
                await_context const*) const noexcept
            {
            }

            results<std::size_t>
            await_resume()
            {
                auto ec = self_->f_.maybe_fail();
                if(ec)
                    return {ec, 0};

                std::size_t n = buffer_size(buffers_);
                if(n == 0)
                    return {std::error_code(), 0};

                std::size_t const old_size = self_->write_data_.size();
                self_->write_data_.resize(old_size + n);
                buffer_copy(make_buffer(
                    self_->write_data_.data() + old_size, n), buffers_, n);
                return {std::error_code(), n};
            }
        };
        return awaitable{this, buffers};
    }
};

static_assert(ReadStream<mock_stream>);
static_assert(WriteStream<mock_stream>);

class any_stream_test
{
public:
    void
    testConstruct()
    {
        // Default construct
        {
            any_stream as;
            BOOST_TEST(!as.has_value());
            BOOST_TEST(!as);
        }

        // Construct from bidirectional stream
        {
            test::fuse f;
            mock_stream ms(f);
            any_stream as(&ms);
            BOOST_TEST(as.has_value());
            BOOST_TEST(static_cast<bool>(as));
        }
    }

    void
    testMove()
    {
        test::fuse f;
        mock_stream ms(f);

        any_stream as1(&ms);
        BOOST_TEST(as1.has_value());

        // Move construct
        any_stream as2(std::move(as1));
        BOOST_TEST(as2.has_value());
        BOOST_TEST(!as1.has_value());

        // Move assign
        any_stream as3;
        as3 = std::move(as2);
        BOOST_TEST(as3.has_value());
        BOOST_TEST(!as2.has_value());
    }

    void
    testMoveAssignOwning()
    {
        // Move-assign over an owning wrapper to exercise the storage_
        // teardown branch in operator=.
        test::fuse f1;
        test::fuse f2;
        any_stream a(mock_stream{f1});
        any_stream b(mock_stream{f2});
        BOOST_TEST(a.has_value());

        a = std::move(b);
        BOOST_TEST(a.has_value());
        BOOST_TEST(!b.has_value());
    }

    void
    testImplicitConversion()
    {
        test::fuse f;
        mock_stream ms(f);
        any_stream as(ms);

        // Implicit conversion to any_read_stream&
        any_read_stream& reader = as;
        BOOST_TEST(reader.has_value());

        // Implicit conversion to any_write_stream&
        any_write_stream& writer = as;
        BOOST_TEST(writer.has_value());
    }

    void
    testReadWrite()
    {
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            mock_stream ms(f);
            ms.provide("hello");

            any_stream as(&ms);

            // Read
            char rbuf[32] = {};
            mutable_buffer rmb(rbuf, sizeof(rbuf));
            auto [ec1, n1] = co_await as.read_some(std::span(&rmb, 1));
            if(ec1)
                co_return;
            BOOST_TEST_EQ(n1, 5u);
            BOOST_TEST_EQ(std::string_view(rbuf, n1), "hello");

            // Write
            char const wdata[] = "world";
            const_buffer wcb(wdata, 5);
            auto [ec2, n2] = co_await as.write_some(std::span(&wcb, 1));
            if(ec2)
                co_return;
            BOOST_TEST_EQ(n2, 5u);
            BOOST_TEST_EQ(ms.written(), "world");
        });
        BOOST_TEST(r.success);
    }

    void
    testReadViaBase()
    {
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            mock_stream ms(f);
            ms.provide("test data");

            any_stream as(&ms);
            any_read_stream& reader = as;

            char buf[32] = {};
            mutable_buffer mb(buf, sizeof(buf));
            auto [ec, n] = co_await reader.read_some(std::span(&mb, 1));
            if(ec)
                co_return;

            BOOST_TEST_EQ(n, 9u);
            BOOST_TEST_EQ(std::string_view(buf, n), "test data");
        });
        BOOST_TEST(r.success);
    }

    void
    testWriteViaBase()
    {
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            mock_stream ms(f);

            any_stream as(&ms);
            any_write_stream& writer = as;

            char const data[] = "test output";
            const_buffer cb(data, 11);
            auto [ec, n] = co_await writer.write_some(std::span(&cb, 1));
            if(ec)
                co_return;

            BOOST_TEST_EQ(n, 11u);
            BOOST_TEST_EQ(ms.written(), "test output");
        });
        BOOST_TEST(r.success);
    }

    // A wrapper destroyed or assigned to while a read or write is
    // parked on the stream it owns ends that operation before
    // destroying the stream.
    void
    testOwningStreamEndsWithOpParked(bool write, bool assign)
    {
        owned_parking_stream::state st;
        owned_parking_stream::state other;
        auto s = std::make_unique<any_stream>(owned_parking_stream(st));
        int dc = 0;
        test_executor ex(dc);
        run_async(ex)([](any_stream& s, bool write) -> task<void>
        {
            char c = 0;
            if(write)
                std::ignore = co_await s.write_some(const_buffer(&c, 1));
            else
                std::ignore = co_await s.read_some(mutable_buffer(&c, 1));
        }(*s, write));
        BOOST_TEST(static_cast<bool>(st.slot));
        BOOST_TEST(st.alive);

        if(assign)
            *s = any_stream(owned_parking_stream(other));
        else
            s.reset();
        BOOST_TEST(!st.alive);
        BOOST_TEST_EQ(st.ops_down, 1);
        BOOST_TEST_EQ(st.late, 0);

        st.slot.reset();
        BOOST_TEST_EQ(st.ops_down, 1);
    }

    void
    testOveralignedStreamAndAwaitables()
    {
        std::uintptr_t stream_addr = 0;
        std::uintptr_t r_addr = 0;
        std::uintptr_t w_addr = 0;
        any_stream as(overaligned_bi_stream{&stream_addr, &r_addr, &w_addr});

        char rbuf[4] = {};
        auto raw = as.read_some(mutable_buffer(rbuf, sizeof(rbuf)));
        BOOST_TEST(raw.await_ready());
        std::ignore = raw.await_resume();

        char const wbuf[4] = {'a', 'b', 'c', 'd'};
        auto waw = as.write_some(const_buffer(wbuf, sizeof(wbuf)));
        BOOST_TEST(waw.await_ready());
        std::ignore = waw.await_resume();

        BOOST_TEST_NE(stream_addr, 0u);
        BOOST_TEST_NE(r_addr, 0u);
        BOOST_TEST_NE(w_addr, 0u);
        BOOST_TEST_EQ(stream_addr % 64u, 0u);
        BOOST_TEST_EQ(r_addr % 64u, 0u);
        BOOST_TEST_EQ(w_addr % 64u, 0u);
    }

    void
    run()
    {
        testOwningStreamEndsWithOpParked(false, false);
        testOwningStreamEndsWithOpParked(false, true);
        testOwningStreamEndsWithOpParked(true, false);
        testOwningStreamEndsWithOpParked(true, true);
        testOveralignedStreamAndAwaitables();
        testConstruct();
        testMove();
        testMoveAssignOwning();
        testImplicitConversion();
        testReadWrite();
        testReadViaBase();
        testWriteViaBase();
        testCustomResultType();
    }

    struct custom_bi_result
    {
        std::error_code ec;
        std::size_t n;
    };

    struct custom_bi_stream
    {
        std::string data = "ping";

        template<MutableBufferSequence MB>
        task<custom_bi_result> read_some(MB buffers)
        {
            auto n = buffer_copy(buffers, make_buffer(data));
            data.erase(0, n);
            co_return custom_bi_result{{}, n};
        }

        template<ConstBufferSequence CB>
        task<custom_bi_result> write_some(CB buffers)
        {
            auto sz = buffer_size(buffers);
            auto prev = data.size();
            data.resize(prev + sz);
            buffer_copy(mutable_buffer(data.data() + prev, sz), buffers);
            co_return custom_bi_result{{}, sz};
        }
    };

    void
    testCustomResultType()
    {
        static_assert(ReadStream<custom_bi_stream>);
        static_assert(WriteStream<custom_bi_stream>);

        any_stream as(custom_bi_stream{});
        int dc = 0;
        test_executor ex(dc);
        run_async(ex)([&]() -> task<> {
            char buf[8] = {};
            auto [ec1, n1] = co_await as.read_some(mutable_buffer(buf, 4));
            BOOST_TEST(!ec1);
            BOOST_TEST_EQ(std::string_view(buf, n1), "ping");

            auto [ec2, n2] = co_await as.write_some(make_buffer(std::string_view("pong")));
            BOOST_TEST(!ec2);
            BOOST_TEST_EQ(n2, 4u);

            auto [ec3, n3] = co_await as.read_some(mutable_buffer(buf, 4));
            BOOST_TEST(!ec3);
            BOOST_TEST_EQ(std::string_view(buf, n3), "pong");
        }());
    }
};

TEST_SUITE(any_stream_test, "boost.capy.io.any_stream");

} // namespace
} // namespace capy
} // namespace boost
