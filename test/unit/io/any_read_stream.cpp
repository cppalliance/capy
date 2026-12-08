//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/io/any_read_stream.hpp>

#include <boost/capy/buffers/buffer_copy.hpp>
#include <boost/capy/buffers/make_buffer.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/cond.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/test/read_stream.hpp>
#include <boost/capy/test/run_blocking.hpp>

#include "test/unit/io/owned_parking_stream.hpp"
#include "test/unit/test_helpers.hpp"

#include <boost/capy/detail/config.hpp>

#include <array>
#include <coroutine>
#include <memory>
#include <span>
#include <string_view>
#include <tuple>
#include <vector>

namespace boost {
namespace capy {

static_assert(ReadStream<any_read_stream>);
static_assert(sizeof(any_read_stream) == 4 * sizeof(void*));
static_assert(sizeof(decltype(
    std::declval<any_read_stream&>().read_some(mutable_buffer{}))) ==
    4 * sizeof(void*));

namespace {

BOOST_CAPY_MSVC_WARNING_PUSH
BOOST_CAPY_MSVC_WARNING_DISABLE(4324) // padded due to alignas
struct alignas(64) overaligned_read_awaitable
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

struct alignas(64) overaligned_read_stream
{
    std::uintptr_t* stream_addr_ = nullptr;
    std::uintptr_t* awaitable_addr_ = nullptr;

    overaligned_read_awaitable read_some(MutableBufferSequence auto)
    {
        if(stream_addr_)
            *stream_addr_ = reinterpret_cast<std::uintptr_t>(this);
        return overaligned_read_awaitable{awaitable_addr_};
    }
};
BOOST_CAPY_MSVC_WARNING_POP

struct rebindable_read_stream : any_read_stream
{
    using any_read_stream::any_read_stream;
    using any_read_stream::rebind;
};

struct pending_read_awaitable
{
    int* counter_;
    pending_read_awaitable(int* c) : counter_(c) {}
    pending_read_awaitable(pending_read_awaitable&& o) noexcept
        : counter_(std::exchange(o.counter_, nullptr)) {}
    ~pending_read_awaitable() { if(counter_) ++(*counter_); }
    bool await_ready() const noexcept { return false; }
    std::coroutine_handle<> await_suspend(std::coroutine_handle<>, await_context const*)
        { return std::noop_coroutine(); }
    results<std::size_t> await_resume()
        { return {std::error_code(), 0}; }
};

// Parks the awaiting coroutine for the test to resume or abandon,
// and counts how often the awaitable is destroyed.
struct parking_read_awaitable
{
    parked* slot_;
    int* down_;
    parking_read_awaitable(parked* s, int* d) : slot_(s), down_(d) {}
    parking_read_awaitable(parking_read_awaitable&& o) noexcept
        : slot_(o.slot_), down_(std::exchange(o.down_, nullptr)) {}
    ~parking_read_awaitable() { if(down_) ++(*down_); }
    bool await_ready() const noexcept { return false; }
    std::coroutine_handle<>
    await_suspend(std::coroutine_handle<> h, await_context const* env) noexcept
    {
        return park_awaitable{slot_}.await_suspend(h, env);
    }
    results<std::size_t> await_resume()
        { return {std::error_code(), 0}; }
};

struct parking_read_stream
{
    parked* slot_;
    int* down_;
    parking_read_awaitable read_some(
        MutableBufferSequence auto)
        { return parking_read_awaitable{slot_, down_}; }
};

struct pending_read_stream
{
    int* counter_;
    pending_read_awaitable read_some(
        MutableBufferSequence auto)
        { return pending_read_awaitable{counter_}; }
};

// Reports readiness without consulting the await_context, like a stream
// whose data is already in user-space memory.
struct ready_read_awaitable
{
    int* suspended_;
    bool await_ready() const noexcept { return true; }
    std::coroutine_handle<> await_suspend(std::coroutine_handle<>, await_context const*)
    {
        ++(*suspended_);
        return std::noop_coroutine();
    }
    results<std::size_t> await_resume()
        { return {std::error_code(), 7}; }
};

struct ready_read_stream
{
    int* suspended_;
    ready_read_awaitable read_some(
        MutableBufferSequence auto)
        { return ready_read_awaitable{suspended_}; }
};

// Reports not-ready, then resumes the awaiting coroutine from
// await_suspend. This exercises the type-erased await_suspend
// thunk, which the always-ready test mocks never reach.
struct resuming_read_awaitable
{
    bool await_ready() const noexcept { return false; }
    std::coroutine_handle<>
    await_suspend(std::coroutine_handle<> h, await_context const*) noexcept
        { return h; }
    results<std::size_t> await_resume() { return {std::error_code(), 7}; }
};

struct resuming_read_stream
{
    resuming_read_awaitable read_some(
        MutableBufferSequence auto)
        { return {}; }
};

// Move constructor throws so owning construction fails after storage
// is allocated but before the stream is constructed. The destructor
// touches a member, so destroying a null instance would fault.
struct throwing_move_read_stream
{
    int* destroyed_;
    explicit throwing_move_read_stream(int* d) : destroyed_(d) {}
    throwing_move_read_stream(throwing_move_read_stream&& o) : destroyed_(o.destroyed_)
        { throw_test_exception_opaque("move ctor"); }
    ~throwing_move_read_stream() { if(destroyed_) ++(*destroyed_); }
    resuming_read_awaitable read_some(
        MutableBufferSequence auto)
        { return {}; }
};

class any_read_stream_test
{
public:
    void
    testConstruct()
    {
        // Default construct
        {
            any_read_stream ars;
            BOOST_TEST(!ars.has_value());
            BOOST_TEST(!ars);
        }

        // Construct from stream
        {
            test::fuse f;
            test::read_stream rs(f);
            any_read_stream ars(&rs);
            BOOST_TEST(ars.has_value());
            BOOST_TEST(static_cast<bool>(ars));
        }

        // Owning construct
        {
            test::fuse f;
            any_read_stream ars(test::read_stream{f});
            BOOST_TEST(ars.has_value());
            BOOST_TEST(static_cast<bool>(ars));
        }
    }

    void
    testMove()
    {
        test::fuse f;
        test::read_stream rs(f);

        any_read_stream ars1(&rs);
        BOOST_TEST(ars1.has_value());

        // Move construct
        any_read_stream ars2(std::move(ars1));
        BOOST_TEST(ars2.has_value());
        BOOST_TEST(!ars1.has_value());

        // Move assign
        any_read_stream ars3;
        ars3 = std::move(ars2);
        BOOST_TEST(ars3.has_value());
        BOOST_TEST(!ars2.has_value());

        // Move assign over live wrapper
        {
            test::fuse f2;
            test::read_stream rs2(f2);

            any_read_stream a(&rs);
            any_read_stream b(&rs2);
            BOOST_TEST(a.has_value());
            BOOST_TEST(b.has_value());

            a = std::move(b);
            BOOST_TEST(a.has_value());
            BOOST_TEST(!b.has_value());
        }
    }

    void
    testReadSome()
    {
        // Test with f.armed to exercise failure injection
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            test::read_stream rs(f);
            rs.provide("hello world");

            any_read_stream ars(&rs);

            char buf[32] = {};
            mutable_buffer mb(buf, sizeof(buf));
            auto [ec, n] = co_await ars.read_some(std::span(&mb, 1));
            if(ec)
                co_return;

            BOOST_TEST_EQ(n, 11u);
            BOOST_TEST_EQ(std::string_view(buf, n), "hello world");
        });
        BOOST_TEST(r.success);
    }

    void
    testReadSomePartial()
    {
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            test::read_stream rs(f);
            rs.provide("hello world");

            any_read_stream ars(&rs);

            char buf[5] = {};
            mutable_buffer mb(buf, sizeof(buf));
            auto [ec, n] = co_await ars.read_some(std::span(&mb, 1));
            if(ec)
                co_return;

            BOOST_TEST_EQ(n, 5u);
            BOOST_TEST_EQ(std::string_view(buf, n), "hello");
            BOOST_TEST_EQ(rs.available(), 6u);
        });
        BOOST_TEST(r.success);
    }

    void
    testReadSomeMultiple()
    {
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            test::read_stream rs(f);
            rs.provide("abcdefghij");

            any_read_stream ars(&rs);

            char buf[3] = {};
            mutable_buffer mb(buf, sizeof(buf));

            auto [ec1, n1] = co_await ars.read_some(std::span(&mb, 1));
            if(ec1)
                co_return;
            BOOST_TEST_EQ(n1, 3u);
            BOOST_TEST_EQ(std::string_view(buf, n1), "abc");

            auto [ec2, n2] = co_await ars.read_some(std::span(&mb, 1));
            if(ec2)
                co_return;
            BOOST_TEST_EQ(n2, 3u);
            BOOST_TEST_EQ(std::string_view(buf, n2), "def");

            auto [ec3, n3] = co_await ars.read_some(std::span(&mb, 1));
            if(ec3)
                co_return;
            BOOST_TEST_EQ(n3, 3u);
            BOOST_TEST_EQ(std::string_view(buf, n3), "ghi");
        });
        BOOST_TEST(r.success);
    }

    void
    testReadSomeEof()
    {
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            test::read_stream rs(f);
            // No data provided - should get EOF

            any_read_stream ars(&rs);

            char buf[32] = {};
            mutable_buffer mb(buf, sizeof(buf));
            auto [ec, n] = co_await ars.read_some(std::span(&mb, 1));
            if(ec && ec != cond::eof)
                co_return;

            BOOST_TEST(ec == cond::eof);
            BOOST_TEST_EQ(n, 0u);
        });
        BOOST_TEST(r.success);
    }

    void
    testReadSomeBufferSequence()
    {
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            test::read_stream rs(f);
            rs.provide("helloworld");

            any_read_stream ars(&rs);

            char buf1[5] = {};
            char buf2[5] = {};
            std::array<mutable_buffer, 2> buffers = {{
                mutable_buffer(buf1, sizeof(buf1)),
                mutable_buffer(buf2, sizeof(buf2))
            }};

            auto [ec, n] = co_await ars.read_some(
                std::span<mutable_buffer const>(buffers));
            if(ec)
                co_return;

            BOOST_TEST_EQ(n, 10u);
            BOOST_TEST_EQ(std::string_view(buf1, 5), "hello");
            BOOST_TEST_EQ(std::string_view(buf2, 5), "world");
        });
        BOOST_TEST(r.success);
    }

    void
    testReadSomeSingleBuffer()
    {
        // Single buffer passed directly (not wrapped in span)
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            test::read_stream rs(f);
            rs.provide("hello world");

            any_read_stream ars(&rs);

            char buf[32] = {};
            mutable_buffer mb(buf, sizeof(buf));
            auto [ec, n] = co_await ars.read_some(mb);
            if(ec)
                co_return;

            BOOST_TEST_EQ(n, 11u);
            BOOST_TEST_EQ(std::string_view(buf, n), "hello world");
        });
        BOOST_TEST(r.success);
    }

    void
    testReadSomeArray()
    {
        // Array of buffers passed directly (not converted to span)
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            test::read_stream rs(f);
            rs.provide("helloworld");

            any_read_stream ars(&rs);

            char buf1[5] = {};
            char buf2[5] = {};
            std::array<mutable_buffer, 2> buffers = {{
                mutable_buffer(buf1, sizeof(buf1)),
                mutable_buffer(buf2, sizeof(buf2))
            }};

            auto [ec, n] = co_await ars.read_some(buffers);
            if(ec)
                co_return;

            BOOST_TEST_EQ(n, 10u);
            BOOST_TEST_EQ(std::string_view(buf1, 5), "hello");
            BOOST_TEST_EQ(std::string_view(buf2, 5), "world");
        });
        BOOST_TEST(r.success);
    }

    void
    testReadSomeEmptyBuffer()
    {
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            test::read_stream rs(f);
            rs.provide("data");

            any_read_stream ars(&rs);

            auto [ec, n] = co_await ars.read_some(mutable_buffer());
            if(ec)
                co_return;

            BOOST_TEST_EQ(n, 0u);
            BOOST_TEST_EQ(rs.available(), 4u);
        });
        BOOST_TEST(r.success);
    }

    // Trichotomy conformance: success implies !ec and n >= 1
    void
    testTrichotomySuccess()
    {
        test::fuse f;
        auto r = f.inert([&](test::fuse&) -> task<> {
            test::read_stream rs(f);
            rs.provide("hello");

            any_read_stream ars(&rs);

            char buf[32] = {};
            auto [ec, n] = co_await ars.read_some(
                mutable_buffer(buf, sizeof(buf)));
            BOOST_TEST(!ec);
            BOOST_TEST_GE(n, 1u);
            BOOST_TEST_EQ(n, 5u);
        });
        BOOST_TEST(r.success);
    }

    // Trichotomy conformance: error implies n == 0
    void
    testTrichotomyError()
    {
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            test::read_stream rs(f);
            rs.provide("hello");

            any_read_stream ars(&rs);

            char buf[32] = {};
            auto [ec, n] = co_await ars.read_some(
                mutable_buffer(buf, sizeof(buf)));
            if(ec)
            {
                BOOST_TEST_EQ(n, 0u);
                co_return;
            }
            BOOST_TEST_GE(n, 1u);
        });
        BOOST_TEST(r.success);
    }

    // Trichotomy conformance: EOF after draining data
    // returns {eof, 0}, not {eof, n}
    void
    testTrichotomyEofAfterDrain()
    {
        test::fuse f;
        auto r = f.inert([&](test::fuse&) -> task<> {
            test::read_stream rs(f);
            rs.provide("hi");

            any_read_stream ars(&rs);

            // Drain all data
            char buf[32] = {};
            auto [ec1, n1] = co_await ars.read_some(
                mutable_buffer(buf, sizeof(buf)));
            BOOST_TEST(!ec1);
            BOOST_TEST_EQ(n1, 2u);

            // Next read discovers EOF
            auto [ec2, n2] = co_await ars.read_some(
                mutable_buffer(buf, sizeof(buf)));
            BOOST_TEST(ec2 == cond::eof);
            BOOST_TEST_EQ(n2, 0u);
        });
        BOOST_TEST(r.success);
    }

    // Trichotomy conformance: empty buffer on exhausted
    // stream returns {success, 0}, not {eof, 0}
    void
    testTrichotomyEmptyBufferExhausted()
    {
        test::fuse f;
        auto r = f.inert([&](test::fuse&) -> task<> {
            test::read_stream rs(f);
            rs.provide("hi");

            any_read_stream ars(&rs);

            // Drain all data
            char buf[32] = {};
            auto [ec1, n1] = co_await ars.read_some(
                mutable_buffer(buf, sizeof(buf)));
            BOOST_TEST(!ec1);
            BOOST_TEST_EQ(n1, 2u);

            // Empty buffer on exhausted stream is a no-op
            auto [ec2, n2] = co_await ars.read_some(
                mutable_buffer());
            BOOST_TEST(!ec2);
            BOOST_TEST_EQ(n2, 0u);
        });
        BOOST_TEST(r.success);
    }

    void
    testReadSomeManyBuffers()
    {
        // read_some is a partial operation — with more than
        // max_iovec_ buffers it processes only the first window.
        constexpr unsigned N = detail::max_iovec_ + 4;

        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            std::string data;
            for(unsigned i = 0; i < N; ++i)
                data.push_back(static_cast<char>('a' + (i % 26)));

            test::read_stream rs(f);
            rs.provide(data);

            any_read_stream ars(&rs);

            char storage[N] = {};
            std::vector<mutable_buffer> buffers;
            for(unsigned i = 0; i < N; ++i)
                buffers.emplace_back(&storage[i], 1);

            auto [ec, n] = co_await ars.read_some(buffers);
            if(ec)
                co_return;

            // Partial — at most max_iovec_ bytes
            BOOST_TEST(!ec);
            BOOST_TEST(n >= 1u);
            BOOST_TEST(n <= std::size_t(detail::max_iovec_));
        });
        BOOST_TEST(r.success);
    }

    void
    testReadyStreamSkipsSuspension()
    {
        // A concrete awaitable that reports readiness completes the
        // erased read without suspending the coroutine: the wrapper
        // forwards await_ready and never calls await_suspend.
        int suspended = 0;
        ready_read_stream rs{&suspended};
        any_read_stream ars(&rs);

        char buf[8];
        auto aw = ars.read_some(mutable_buffer(buf, sizeof(buf)));
        BOOST_TEST(aw.await_ready());
        auto [ec, n] = aw.await_resume();
        BOOST_TEST(!ec);
        BOOST_TEST_EQ(n, 7u);
        BOOST_TEST_EQ(suspended, 0);
    }

    void
    testDestroyWithActiveAwaitable()
    {
        // Verify destructor cleans up an in-flight awaitable.
        // Flat vtable: await_ready constructs the inner awaitable
        // and sets awaitable_active_ = true.
        int destroyed = 0;
        pending_read_stream ps{&destroyed};
        {
            any_read_stream ars(&ps);
            char buf[1];
            auto aw = ars.read_some(mutable_buffer(buf, 1));
            BOOST_TEST(!aw.await_ready());
        }
        BOOST_TEST_EQ(destroyed, 1);
    }

    // A started read moved to another awaitable takes its claim with
    // it, so the wrapper's teardown leaves the moved-to awaitable owning
    // nothing.
    void
    testMoveStartedAwaitable()
    {
        int destroyed = 0;
        pending_read_stream ps{&destroyed};
        {
            auto s = std::make_unique<any_read_stream>(&ps);
            char data[1];
            auto aw = s->read_some(mutable_buffer(data, 1));
            BOOST_TEST(!aw.await_ready());
            auto moved = std::move(aw);
            s.reset();
            BOOST_TEST_EQ(destroyed, 1);
        }
        BOOST_TEST_EQ(destroyed, 1);
    }

    void
    testMoveAssignWithActiveAwaitable()
    {
        int destroyed = 0;
        pending_read_stream ps{&destroyed};
        {
            any_read_stream ars(&ps);
            char buf[1];
            auto aw = ars.read_some(mutable_buffer(buf, 1));
            BOOST_TEST(!aw.await_ready());

            any_read_stream empty;
            ars = std::move(empty);
            BOOST_TEST_EQ(destroyed, 1);
        }
    }

    void
    testMoveAssignOwning()
    {
        // Move-assign over an owning wrapper to exercise the
        // storage_ teardown branch in operator=.
        test::fuse f1;
        test::fuse f2;
        any_read_stream a(test::read_stream{f1});
        any_read_stream b(test::read_stream{f2});
        BOOST_TEST(a.has_value());

        a = std::move(b);
        BOOST_TEST(a.has_value());
        BOOST_TEST(!b.has_value());
    }

    void
    testConstructThrows()
    {
        // Owning construction whose stream move-ctor throws must not
        // run the stream destructor on a null pointer.
        int destroyed = 0;
        BOOST_TEST_THROWS(
            any_read_stream(throwing_move_read_stream{&destroyed}),
            test_exception);
        BOOST_TEST_EQ(destroyed, 1);
    }

    void
    testReadSomeSuspends()
    {
        // Drive a read whose awaitable suspends and then resumes,
        // covering the type-erased await_suspend forwarding.
        resuming_read_stream rs;
        any_read_stream ars(&rs);

        auto coro = [&]() -> task<std::size_t> {
            char buf[1];
            auto [ec, n] = co_await ars.read_some(mutable_buffer(buf, 1));
            if(ec)
                co_return 0;
            co_return n;
        };

        std::size_t result{};
        test::run_blocking([&](std::size_t v) { result = v; })(coro());
        BOOST_TEST_EQ(result, 7u);
    }

    // A chain unwound while parked in a type-erased read destroys the
    // read it waited on, as it would the stream's own awaitable.
    void
    testUnwindDestroysInnerRead()
    {
        parked slot;
        int down = 0;
        parking_read_stream ps{&slot, &down};
        any_read_stream s(&ps);
        int dc = 0;
        test_executor ex(dc);
        run_async(ex)([](any_read_stream& s) -> task<void>
        {
            char c = 0;
            std::ignore = co_await s.read_some(mutable_buffer(&c, 1));
        }(s));
        BOOST_TEST(static_cast<bool>(slot));
        {
            // Another read, made but never awaited, owns nothing.
            char d = 0;
            auto unused = s.read_some(mutable_buffer(&d, 1));
        }
        BOOST_TEST_EQ(down, 0);
        slot.reset();
        BOOST_TEST_EQ(down, 1);
    }

    // A wrapper destroyed while a read is parked on it has already
    // destroyed that read; unwinding the chain afterwards must not
    // touch the wrapper.
    void
    testUnwindAfterWrapperDestroyed()
    {
        parked slot;
        int down = 0;
        parking_read_stream ps{&slot, &down};
        auto s = std::make_unique<any_read_stream>(&ps);
        int dc = 0;
        test_executor ex(dc);
        run_async(ex)([](any_read_stream& s) -> task<void>
        {
            char c = 0;
            std::ignore = co_await s.read_some(mutable_buffer(&c, 1));
        }(*s));
        BOOST_TEST(static_cast<bool>(slot));
        s.reset();
        BOOST_TEST_EQ(down, 1);
        slot.reset();
        BOOST_TEST_EQ(down, 1);
    }

    // A read unwound after its stream was assigned to leaves the
    // read the stream started since then alone.
    void
    testUnwindAfterStreamAssigned()
    {
        parked first;
        parked second;
        int down = 0;
        parking_read_stream ps1{&first, &down};
        parking_read_stream ps2{&second, &down};
        any_read_stream s(&ps1);
        int dc = 0;
        test_executor ex(dc);
        auto op = [](any_read_stream& s) -> task<void>
        {
            char c = 0;
            std::ignore = co_await s.read_some(mutable_buffer(&c, 1));
        };
        run_async(ex)(op(s));
        BOOST_TEST(static_cast<bool>(first));
        s = any_read_stream(&ps2);
        BOOST_TEST_EQ(down, 1);
        run_async(ex)(op(s));
        BOOST_TEST(static_cast<bool>(second));
        first.reset();
        BOOST_TEST_EQ(down, 1);
        second.reset();
        BOOST_TEST_EQ(down, 2);
    }

    // A wrapper destroyed or assigned to while a read is parked on the
    // stream it owns ends that read before destroying the stream.
    void
    testOwningStreamEndsWithReadParked(bool assign)
    {
        owned_parking_stream::state st;
        owned_parking_stream::state other;
        auto s = std::make_unique<any_read_stream>(owned_parking_stream(st));
        int dc = 0;
        test_executor ex(dc);
        run_async(ex)([](any_read_stream& s) -> task<void>
        {
            char c = 0;
            std::ignore = co_await s.read_some(mutable_buffer(&c, 1));
        }(*s));
        BOOST_TEST(static_cast<bool>(st.slot));
        BOOST_TEST(st.alive);

        if(assign)
            *s = any_read_stream(owned_parking_stream(other));
        else
            s.reset();
        BOOST_TEST(!st.alive);
        BOOST_TEST_EQ(st.ops_down, 1);
        BOOST_TEST_EQ(st.late, 0);

        st.slot.reset();
        BOOST_TEST_EQ(st.ops_down, 1);
    }

    void
    testOveralignedStreamAndAwaitable()
    {
        std::uintptr_t stream_addr = 0;
        std::uintptr_t aw_addr = 0;
        {
            any_read_stream ars(
                overaligned_read_stream{&stream_addr, &aw_addr});
            char buf[4] = {};
            auto aw = ars.read_some(mutable_buffer(buf, sizeof(buf)));
            BOOST_TEST(aw.await_ready());
            auto [ec, n] = aw.await_resume();
            BOOST_TEST(!ec);
            BOOST_TEST_EQ(n, 4u);
            BOOST_TEST_NE(stream_addr, 0u);
            BOOST_TEST_NE(aw_addr, 0u);
            BOOST_TEST_EQ(stream_addr % 64u, 0u);
            BOOST_TEST_EQ(aw_addr % 64u, 0u);
        }
        stream_addr = 0;
        aw_addr = 0;
        {
            overaligned_read_stream rs{&stream_addr, &aw_addr};
            any_read_stream ars(&rs);
            char buf[4] = {};
            auto aw = ars.read_some(mutable_buffer(buf, sizeof(buf)));
            BOOST_TEST(aw.await_ready());
            auto [ec, n] = aw.await_resume();
            BOOST_TEST(!ec);
            BOOST_TEST_EQ(n, 4u);
            BOOST_TEST_EQ(aw_addr % 64u, 0u);
        }
    }

    void
    testConsecutiveAwaitReadyEndsPrevious()
    {
        int destroyed = 0;
        pending_read_stream ps{&destroyed};
        any_read_stream ars(&ps);
        char buf[1] = {};
        auto aw1 = ars.read_some(mutable_buffer(buf, 1));
        BOOST_TEST(!aw1.await_ready());
        BOOST_TEST_EQ(destroyed, 0);

        auto aw2 = ars.read_some(mutable_buffer(buf, 1));
        BOOST_TEST(!aw2.await_ready());
        BOOST_TEST_EQ(destroyed, 1);
    }

    void
    testRebind()
    {
        test::fuse f1;
        test::fuse f2;
        test::read_stream rs1(f1);
        test::read_stream rs2(f2);
        rs1.provide("one");
        rs2.provide("two");

        rebindable_read_stream s(&rs1);
        s.rebind(rs2);

        test::run_blocking()([&]() -> task<> {
            char buf[8] = {};
            auto [ec, n] = co_await s.read_some(mutable_buffer(buf, sizeof(buf)));
            BOOST_TEST(!ec);
            BOOST_TEST_EQ(std::string_view(buf, n), "two");
        }());
    }

    void
    run()
    {
        testOwningStreamEndsWithReadParked(false);
        testOwningStreamEndsWithReadParked(true);
        testOveralignedStreamAndAwaitable();
        testConsecutiveAwaitReadyEndsPrevious();
        testRebind();
        testConstruct();
        testMove();
        testReadSome();
        testUnwindDestroysInnerRead();
        testUnwindAfterStreamAssigned();
        testUnwindAfterWrapperDestroyed();
        testReadSomePartial();
        testReadSomeMultiple();
        testReadSomeEof();
        testReadSomeBufferSequence();
        testReadSomeSingleBuffer();
        testReadSomeArray();
        testReadSomeEmptyBuffer();
        testTrichotomySuccess();
        testTrichotomyError();
        testTrichotomyEofAfterDrain();
        testTrichotomyEmptyBufferExhausted();
        testReadSomeManyBuffers();
        testReadyStreamSkipsSuspension();
        testDestroyWithActiveAwaitable();
        testMoveAssignWithActiveAwaitable();
        testMoveStartedAwaitable();
        testMoveAssignOwning();
        testConstructThrows();
        testReadSomeSuspends();
        testCustomResultType();
    }

    struct custom_read_result
    {
        std::error_code ec;
        std::size_t n;
    };

    struct custom_task_read_stream
    {
        std::string_view src = "abc";

        template<MutableBufferSequence MB>
        task<custom_read_result> read_some(MB buffers)
        {
            if(src.empty())
                co_return custom_read_result{error::eof, 0};
            auto n = buffer_copy(buffers, make_buffer(src));
            src.remove_prefix(n);
            co_return custom_read_result{{}, n};
        }
    };

    struct ref_read_awaitable
    {
        custom_read_result res{{}, 2};
        bool await_ready() const noexcept { return true; }
        void await_suspend(std::coroutine_handle<>, await_context const*) noexcept {}
        custom_read_result const& await_resume() const noexcept { return res; }
    };

    struct pair_read_awaitable
    {
        bool await_ready() const noexcept { return true; }
        void await_suspend(std::coroutine_handle<>, await_context const*) noexcept {}
        std::pair<std::error_code, std::size_t> await_resume() const noexcept
        {
            return {{}, 5};
        }
    };

    struct ref_read_stream
    {
        template<MutableBufferSequence MB>
        ref_read_awaitable read_some(MB)
        {
            return {};
        }
    };

    struct pair_read_stream
    {
        template<MutableBufferSequence MB>
        pair_read_awaitable read_some(MB)
        {
            return {};
        }
    };

    void
    testCustomResultType()
    {
        static_assert(ReadStream<custom_task_read_stream>);
        static_assert(ReadStream<ref_read_stream>);
        static_assert(ReadStream<pair_read_stream>);

        // Non-owning and owning wrappers over custom result streams
        custom_task_read_stream s1;
        any_read_stream ars_ref(&s1);
        any_read_stream ars_own(custom_task_read_stream{});
        any_read_stream ars_lval{ref_read_stream{}};
        any_read_stream ars_pair{pair_read_stream{}};

        test::run_blocking()([&]() -> task<> {
            char buf[8] = {};
            auto [ec1, n1] = co_await ars_ref.read_some(mutable_buffer(buf, sizeof(buf)));
            BOOST_TEST(!ec1);
            BOOST_TEST_EQ(std::string_view(buf, n1), "abc");

            auto [ec2, n2] = co_await ars_ref.read_some(mutable_buffer(buf, sizeof(buf)));
            BOOST_TEST(ec2 == cond::eof);
            BOOST_TEST_EQ(n2, 0u);

            auto [ec3, n3] = co_await ars_own.read_some(mutable_buffer(buf, sizeof(buf)));
            BOOST_TEST(!ec3);
            BOOST_TEST_EQ(n3, 3u);

            auto [ec4, n4] = co_await ars_lval.read_some(mutable_buffer(buf, sizeof(buf)));
            BOOST_TEST(!ec4);
            BOOST_TEST_EQ(n4, 2u);

            auto [ec5, n5] = co_await ars_pair.read_some(mutable_buffer(buf, sizeof(buf)));
            BOOST_TEST(!ec5);
            BOOST_TEST_EQ(n5, 5u);
        }());
    }
};

TEST_SUITE(any_read_stream_test, "boost.capy.io.any_read_stream");

} // namespace
} // namespace capy
} // namespace boost
