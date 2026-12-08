//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/io/write_now.hpp>

#include <boost/capy/buffers/make_buffer.hpp>
#include <boost/capy/error.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/ex/executor_ref.hpp>
#include <boost/capy/ex/frame_allocator.hpp>
#include <boost/capy/ex/run.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/this_coro.hpp>
#include <boost/capy/test/fuse.hpp>
#include <boost/capy/test/run_blocking.hpp>
#include <boost/capy/test/write_stream.hpp>

#include "test/unit/death_test.hpp"
#include "test/unit/test_helpers.hpp"

#include <algorithm>
#include <array>
#include <coroutine>
#include <memory_resource>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>

namespace boost {
namespace capy {
namespace {

// A write stream whose write awaitable suspends, then resumes from
// await_suspend. This drives write_now's await_transform wrapper
// forwarding that the always-ready test stream never reaches.
struct suspending_write_awaitable
{
    bool await_ready() const noexcept { return false; }
    std::coroutine_handle<>
    await_suspend(std::coroutine_handle<> h, await_context const*) noexcept
        { return h; }
    results<std::size_t> await_resume() { return {std::error_code(), 5}; }
};

struct suspending_write_stream
{
    suspending_write_awaitable write_some(ConstBufferSequence auto)
        { return {}; }
};

// A stream whose write_some parks the writer for the test.
struct parking_stream
{
    parked* slot;

    struct write_awaitable
    {
        parked* slot;
        bool await_ready() const noexcept { return false; }
        std::coroutine_handle<>
        await_suspend(std::coroutine_handle<> h, await_context const* env) noexcept
        {
            if(env->chain)
                slot->chain_ = env->park(h);
            slot->raw_h_ = h;
            return std::noop_coroutine();
        }
        results<std::size_t> await_resume() const noexcept
        {
            return {std::error_code(), 1};
        }
    };

    template<class Buffers>
    write_awaitable write_some(Buffers const&)
    {
        return {slot};
    }
};
static_assert(WriteStream<parking_stream>);

// A stream whose write_some initiates work when called and counts
// write_some and await_ready invocations.
struct counting_suspending_stream
{
    std::string sink;
    std::size_t max_chunk = 1024;
    int write_some_calls = 0;
    int await_ready_calls = 0;

    struct write_awaitable
    {
        int* ready_calls;
        std::size_t n;

        bool await_ready() noexcept
        {
            ++(*ready_calls);
            return false;
        }

        std::coroutine_handle<>
        await_suspend(
            std::coroutine_handle<> h,
            await_context const*) const noexcept
        {
            return h;
        }

        results<std::size_t> await_resume() const noexcept
        {
            return {std::error_code(), n};
        }
    };

    template<ConstBufferSequence CB>
    write_awaitable write_some(CB const& buffers)
    {
        ++write_some_calls;
        std::size_t rem = max_chunk;
        std::size_t written = 0;
        for(auto it = buffer_sequence_begin(buffers);
            it != buffer_sequence_end(buffers) && rem > 0; ++it)
        {
            const_buffer b(*it);
            std::size_t take = (std::min)(b.size(), rem);
            sink.append(
                static_cast<char const*>(b.data()), take);
            written += take;
            rem -= take;
        }
        return {&await_ready_calls, written};
    }
};
static_assert(WriteStream<counting_suspending_stream>);

// A stream whose synchronous write_some reports a configured result.
struct immediate_result_stream
{
    std::error_code ec;
    std::size_t n;

    struct write_awaitable
    {
        std::error_code ec;
        std::size_t n;

        bool await_ready() const noexcept { return true; }

        void await_suspend(
            std::coroutine_handle<>,
            await_context const*) const noexcept
        {
        }

        results<std::size_t> await_resume() const noexcept
        {
            return {ec, n};
        }
    };

    template<ConstBufferSequence CB>
    write_awaitable write_some(CB const&)
    {
        return {ec, n};
    }
};
static_assert(WriteStream<immediate_result_stream>);

// A stream whose write_some returns a plain aggregate (no std::get).
struct agg_write_result
{
    std::error_code ec;
    std::size_t n;
};

struct aggregate_write_stream
{
    bool ready;
    std::string written;

    struct write_awaitable
    {
        bool ready;
        std::size_t n;

        bool await_ready() const noexcept { return ready; }

        std::coroutine_handle<>
        await_suspend(
            std::coroutine_handle<> h,
            await_context const*) const noexcept
        {
            return h;
        }

        agg_write_result await_resume() const noexcept
        {
            return {std::error_code(), n};
        }
    };

    template<ConstBufferSequence CB>
    write_awaitable write_some(CB const& buffers)
    {
        std::size_t total = 0;
        for(auto it = buffer_sequence_begin(buffers);
            it != buffer_sequence_end(buffers); ++it)
        {
            const_buffer b(*it);
            written.append(
                static_cast<char const*>(b.data()), b.size());
            total += b.size();
        }
        return {ready, total};
    }
};
static_assert(WriteStream<aggregate_write_stream>);

// A stream whose write fails inside await_suspend.
struct throwing_stream
{
    struct write_awaitable
    {
        bool await_ready() const noexcept { return false; }
        void await_suspend(std::coroutine_handle<>, await_context const*)
        {
            throw std::runtime_error("suspend");
        }
        results<std::size_t> await_resume() const noexcept
        {
            return {};
        }
    };

    template<class Buffers>
    write_awaitable write_some(Buffers const&)
    {
        return {};
    }
};
static_assert(WriteStream<throwing_stream>);

struct tls_recording_stream
{
    std::pmr::memory_resource** seen_write_some;
    std::pmr::memory_resource** seen_suspend;

    struct write_awaitable
    {
        std::pmr::memory_resource** seen_suspend;
        std::size_t n;

        bool await_ready() const noexcept { return false; }

        std::coroutine_handle<>
        await_suspend(
            std::coroutine_handle<> h,
            await_context const*) const noexcept
        {
            *seen_suspend = get_current_frame_allocator();
            return h;
        }

        results<std::size_t> await_resume() const noexcept
        {
            return {std::error_code{}, n};
        }
    };

    template<ConstBufferSequence CB>
    write_awaitable write_some(CB const& buffers)
    {
        *seen_write_some = get_current_frame_allocator();
        return {seen_suspend, buffer_size(buffers)};
    }
};
static_assert(WriteStream<tls_recording_stream>);

// A stream that accepts at most max_chunk bytes per write_some. The
// first ready_calls writes complete immediately, later ones suspend.
// The write at index fail_at reports broken_pipe along with up to
// fail_bytes bytes. Bytes are committed in await_resume, so a write
// that is created but never resumed transfers nothing.
struct partial_then_suspend_stream
{
    static constexpr std::size_t never = std::size_t(-1);

    std::string data;
    std::size_t max_chunk = 3;
    std::size_t ready_calls = 0;
    std::size_t fail_at = never;
    std::size_t fail_bytes = 0;
    std::size_t completed = 0;
    std::size_t suspended = 0;

    struct write_awaitable
    {
        partial_then_suspend_stream* s;
        bool ready;
        std::string bytes;

        bool await_ready() const noexcept { return ready; }

        std::coroutine_handle<>
        await_suspend(std::coroutine_handle<> h, await_context const*) noexcept
        {
            ++s->suspended;
            return h;
        }

        results<std::size_t> await_resume()
        {
            if(s->completed++ == s->fail_at)
            {
                std::size_t const n = (std::min)(s->fail_bytes, bytes.size());
                s->data.append(bytes, 0, n);
                return {std::make_error_code(std::errc::broken_pipe), n};
            }
            s->data += bytes;
            return {std::error_code(), bytes.size()};
        }
    };

    void
    reset(
        std::size_t chunk,
        std::size_t ready,
        std::size_t fail = never,
        std::size_t fail_n = 0)
    {
        data.clear();
        max_chunk = chunk;
        ready_calls = ready;
        fail_at = fail;
        fail_bytes = fail_n;
        completed = 0;
        suspended = 0;
    }

    template<ConstBufferSequence CB>
    write_awaitable write_some(CB const& buffers)
    {
        std::string bytes;
        auto const end = buffer_sequence_end(buffers);
        for(auto it = buffer_sequence_begin(buffers);
            it != end && bytes.size() < max_chunk; ++it)
        {
            const_buffer b(*it);
            bytes.append(
                static_cast<char const*>(b.data()),
                (std::min)(b.size(), max_chunk - bytes.size()));
        }
        return {this, completed < ready_calls, std::move(bytes)};
    }
};
static_assert(WriteStream<partial_then_suspend_stream>);

class write_now_test
{
public:
    void
    testSingleBuffer()
    {
        // Complete write
        {
            test::fuse f;
            auto r = f.armed([&](test::fuse&) -> task<> {
                test::write_stream ws(f);
                write_now wn(ws);

                std::string_view sv("hello world");
                auto [ec, n] = co_await wn(make_buffer(sv));
                if(ec)
                    co_return;

                BOOST_TEST_EQ(n, 11u);
                BOOST_TEST_EQ(ws.data(), "hello world");
            });
            BOOST_TEST(r.success);
        }

        // Exact size
        {
            test::fuse f;
            auto r = f.armed([&](test::fuse&) -> task<> {
                test::write_stream ws(f);
                write_now wn(ws);

                std::string_view sv("exact");
                auto [ec, n] = co_await wn(make_buffer(sv));
                if(ec)
                    co_return;

                BOOST_TEST_EQ(n, 5u);
                BOOST_TEST_EQ(ws.data(), "exact");
            });
            BOOST_TEST(r.success);
        }
    }

    void
    testEmptyBuffer()
    {
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            test::write_stream ws(f);
            write_now wn(ws);

            auto [ec, n] = co_await wn(const_buffer());
            if(ec)
                co_return;

            BOOST_TEST_EQ(n, 0u);
            BOOST_TEST(ws.data().empty());
        });
        BOOST_TEST(r.success);
    }

    void
    testBufferArray()
    {
        // Two buffers
        {
            test::fuse f;
            auto r = f.armed([&](test::fuse&) -> task<> {
                test::write_stream ws(f);
                write_now wn(ws);

                std::string s1("hello");
                std::string s2("world");
                std::array<const_buffer, 2> bufs{{
                    const_buffer(s1.data(), s1.size()),
                    const_buffer(s2.data(), s2.size())
                }};

                auto [ec, n] = co_await wn(bufs);
                if(ec)
                    co_return;

                BOOST_TEST_EQ(n, 10u);
                BOOST_TEST_EQ(ws.data(), "helloworld");
            });
            BOOST_TEST(r.success);
        }

        // First buffer empty
        {
            test::fuse f;
            auto r = f.armed([&](test::fuse&) -> task<> {
                test::write_stream ws(f);
                write_now wn(ws);

                std::string s2("world");
                std::array<const_buffer, 2> bufs{{
                    const_buffer(),
                    const_buffer(s2.data(), s2.size())
                }};

                auto [ec, n] = co_await wn(bufs);
                if(ec)
                    co_return;

                BOOST_TEST_EQ(n, 5u);
                BOOST_TEST_EQ(ws.data(), "world");
            });
            BOOST_TEST(r.success);
        }
    }

    void
    testBufferPair()
    {
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            test::write_stream ws(f);
            write_now wn(ws);

            std::string s1("ab");
            std::string s2("cdefgh");
            std::array<const_buffer, 2> bp{{
                const_buffer(s1.data(), s1.size()),
                const_buffer(s2.data(), s2.size())
            }};

            auto [ec, n] = co_await wn(bp);
            if(ec)
                co_return;

            BOOST_TEST_EQ(n, 8u);
            BOOST_TEST_EQ(ws.data(), "abcdefgh");
        });
        BOOST_TEST(r.success);
    }

    void
    testLargeData()
    {
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            test::write_stream ws(f);
            write_now wn(ws);

            std::string large(10000, 'x');
            auto [ec, n] = co_await wn(make_buffer(large));
            if(ec)
                co_return;

            BOOST_TEST_EQ(n, 10000u);
            BOOST_TEST_EQ(ws.data().size(), 10000u);
            BOOST_TEST(ws.data() == large);
        });
        BOOST_TEST(r.success);
    }

    void
    testChunkedWrite()
    {
        // write_stream with max_write_size forces partial writes,
        // which means multiple loop iterations in the fast path.
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            test::write_stream ws(f, 3);
            write_now wn(ws);

            std::string_view sv("hello world");
            auto [ec, n] = co_await wn(make_buffer(sv));
            if(ec)
                co_return;

            BOOST_TEST_EQ(n, 11u);
            BOOST_TEST_EQ(ws.data(), "hello world");
        });
        BOOST_TEST(r.success);
    }

    void
    testFuseError()
    {
        int error_count = 0;
        int success_count = 0;

        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            test::write_stream ws(f);
            write_now wn(ws);

            std::string_view sv("test data");
            auto [ec, n] = co_await wn(make_buffer(sv));
            if(ec)
            {
                ++error_count;
                co_return;
            }
            ++success_count;
        });

        BOOST_TEST(r.success);
        BOOST_TEST(error_count > 0);
        BOOST_TEST(success_count > 0);
    }

    void
    testFrameReuse()
    {
        // Multiple calls on the same write_now to exercise
        // the frame cache.
        test::fuse f;
        auto r = f.armed([&](test::fuse&) -> task<> {
            test::write_stream ws(f);
            write_now wn(ws);

            std::string_view sv1("first");
            auto [ec1, n1] = co_await wn(make_buffer(sv1));
            if(ec1)
                co_return;

            std::string_view sv2("second");
            auto [ec2, n2] = co_await wn(make_buffer(sv2));
            if(ec2)
                co_return;

            BOOST_TEST_EQ(n1, 5u);
            BOOST_TEST_EQ(n2, 6u);
            BOOST_TEST_EQ(ws.data(), "firstsecond");
        });
        BOOST_TEST(r.success);
    }

    void
    testSuspendingWrite()
    {
        // Drive a write whose inner awaitable suspends, exercising the
        // await_transform wrapper's await_suspend forwarding.
        suspending_write_stream ws;
        write_now wn(ws);

        auto coro = [&]() -> task<std::size_t> {
            char const data[] = "hello";
            auto [ec, n] = co_await wn(const_buffer(data, 5));
            if(ec)
                co_return 0;
            co_return n;
        };

        std::size_t result{};
        test::run_blocking([&](std::size_t v) { result = v; })(coro());
        BOOST_TEST_EQ(result, 5u);
    }

    void
    testFrameRealloc()
    {
        // The internal coroutine stores its buffer sequence in the frame
        // by value, so an operation with a much larger sequence than the
        // cached one forces the frame cache to reallocate, freeing the
        // smaller frame. Each op is scoped so its coroutine is destroyed
        // before the next allocation reclaims the cached frame.
        suspending_write_stream ws;
        write_now wn(ws);

        std::array<const_buffer, 1> small_bufs{};
        std::array<const_buffer, 256> large_bufs{};
        { auto op = wn(small_bufs); (void)op; }  // caches the smaller frame
        { auto op = wn(large_bufs); (void)op; }  // larger frame: realloc + free
        BOOST_TEST(true);
    }

    // Overlap violates the precondition and asserts in debug builds;
    // these check that release builds still keep each op intact.
#ifdef NDEBUG
    // Operations created before either is awaited must not share or
    // free each other's frame.
    void
    testOverlapBeforeAwait()
    {
        // Same buffer type: both would land in the same cached frame
        {
            test::write_stream ws;
            write_now wn(ws);
            results<std::size_t> r1{}, r2{};
            test::run_blocking()([&]() -> task<> {
                auto op1 = wn(const_buffer("aaaa", 4));
                auto op2 = wn(const_buffer("bb", 2));
                r1 = co_await std::move(op1);
                r2 = co_await std::move(op2);
            }());
            BOOST_TEST(!std::get<0>(r1));
            BOOST_TEST_EQ(std::get<1>(r1), 4u);
            BOOST_TEST(!std::get<0>(r2));
            BOOST_TEST_EQ(std::get<1>(r2), 2u);
            BOOST_TEST_EQ(ws.data(), "aaaabb");
        }

        // Larger frame: would free the first op's frame
        {
            test::write_stream ws;
            write_now wn(ws);
            results<std::size_t> r1{}, r2{};
            test::run_blocking()([&]() -> task<> {
                auto op1 = wn(const_buffer("aaaa", 4));
                std::array<const_buffer, 8> big{};
                big[0] = const_buffer("bbbb", 4);
                auto op2 = wn(big);
                r1 = co_await std::move(op1);
                r2 = co_await std::move(op2);
            }());
            BOOST_TEST_EQ(std::get<1>(r1), 4u);
            BOOST_TEST_EQ(std::get<1>(r2), 4u);
            BOOST_TEST_EQ(ws.data(), "aaaabbbb");
        }

        // Awaited in reverse order, then the cache is usable again
        {
            test::write_stream ws;
            write_now wn(ws);
            test::run_blocking()([&]() -> task<> {
                {
                    auto op1 = wn(const_buffer("aa", 2));
                    auto op2 = wn(const_buffer("bb", 2));
                    auto op3 = wn(const_buffer("cc", 2));
                    std::ignore = co_await std::move(op3);
                    std::ignore = co_await std::move(op2);
                    std::ignore = co_await std::move(op1);
                }
                std::ignore = co_await wn(const_buffer("dd", 2));
            }());
            BOOST_TEST_EQ(ws.data(), "ccbbaadd");
        }
    }

    // An operation created while another is suspended mid-write must
    // not touch the suspended operation's frame.
    void
    testOverlapWhileSuspended()
    {
        parked slot1;
        parked slot2;
        parking_stream s{&slot1};
        write_now wn(s);
        std::size_t n1 = 0;
        std::size_t n2 = 0;
        auto write_one = [&]() -> task<void>
        {
            char c = 'x';
            auto [ec, n] = co_await wn(const_buffer(&c, 1));
            n1 = n;
        };
        auto write_many = [&]() -> task<void>
        {
            char c = 'y';
            std::array<const_buffer, 64> bufs{};
            bufs[0] = const_buffer(&c, 1);
            auto [ec, n] = co_await wn(bufs);
            n2 = n;
        };
        int count = 0;
        test_executor ex(count);
        run_async(ex)(write_one());
        BOOST_TEST(slot1);
        s.slot = &slot2;
        run_async(ex)(write_many());
        BOOST_TEST(slot2);
        std::exchange(slot1, parked{}).resume();
        BOOST_TEST_EQ(n1, 1u);
        std::exchange(slot2, parked{}).resume();
        BOOST_TEST_EQ(n2, 1u);
    }
#endif

    // Tearing down a parked write destroys the awaiting chain once,
    // including the write_now that holds the op's frame memory.
    void
    testTeardownOfParkedWriteDestroysChainOnce()
    {
        alloc_counts st;
        int parent_down = 0;
        parked slot;
        parking_stream s{&slot};
        auto parent = [&](destroy_count_t) -> task<void>
        {
            write_now wn(s);
            char c = 'x';
            std::ignore = co_await wn(const_buffer(&c, 1));
        };
        int n = 0;
        test_executor ex(n);
        run_async(ex, counting_allocator<std::byte>(st))(
            parent(destroy_count_t(parent_down)));
        BOOST_TEST(slot);
        slot.reset();
        BOOST_TEST_EQ(parent_down, 1);
        BOOST_TEST(st.allocs > 1);
        BOOST_TEST(st.balanced());
    }

#if !defined(_WIN32)
    // Destroying the parent from above while its write is parked
    // destroys the write's lent frame from above, which terminates.
    void
    testDestroyParentAwaitingWriteTerminates()
    {
        BOOST_TEST(terminates([] {
            parked slot;
            parking_stream s{&slot};
            auto parent = [&]() -> task<void>
            {
                write_now wn(s);
                char c = 'x';
                std::ignore = co_await wn(const_buffer(&c, 1));
            };
            int n = 0;
            test_executor caller(n);
            await_context env{executor_ref(caller), {}, nullptr};
            // Started by hand, not lent, so this destroys it from above.
            auto t = parent();
            t.handle().promise().set_environment(&env);
            t.handle().resume();
        }));
    }
#endif

    // A teardown on the second write tears down a reused cached frame.
    void
    testTeardownOfReusedFrame()
    {
        int parent_down = 0;
        std::size_t first = 0;
        parked slot;
        parking_stream s{&slot};
        auto parent = [&](destroy_count_t) -> task<void>
        {
            write_now wn(s);
            char c = 'x';
            auto [ec, n] = co_await wn(const_buffer(&c, 1));
            first = n;
            std::ignore = co_await wn(const_buffer(&c, 1));
        };
        int n = 0;
        test_executor ex(n);
        run_async(ex)(parent(destroy_count_t(parent_down)));
        BOOST_TEST(slot);
        std::exchange(slot, parked{}).resume();
        BOOST_TEST_EQ(first, 1u);
        BOOST_TEST_EQ(parent_down, 0);
        BOOST_TEST(slot);
        slot.reset();
        BOOST_TEST_EQ(parent_down, 1);
    }

    // An exception from the stream's await_suspend reaches the caller.
    void
    testAwaitSuspendThrows()
    {
        bool caught = false;
        throwing_stream s;
        auto parent = [&]() -> task<void>
        {
            write_now wn(s);
            char c = 'x';
            std::ignore = co_await wn(const_buffer(&c, 1));
        };
        int n = 0;
        test_executor ex(n);
        run_async(ex, [] {}, [&](std::exception_ptr ep) {
            try { std::rethrow_exception(ep); }
            catch (std::runtime_error const&) { caught = true; }
        })(parent());
        BOOST_TEST(caught);
    }

    void
    testAggregateResult()
    {
        for(bool ready : {true, false})
        {
            aggregate_write_stream ws{ready, {}};
            write_now wn(ws);

            auto coro = [&]() -> task<std::size_t> {
                std::string_view sv("hello");
                auto [ec, n] = co_await wn(make_buffer(sv));
                BOOST_TEST(!ec);
                co_return n;
            };

            std::size_t result{};
            test::run_blocking([&](std::size_t v) { result = v; })(coro());
            BOOST_TEST_EQ(result, 5u);
            BOOST_TEST_EQ(ws.written, "hello");
        }
    }

    void
    testSuspendingWriteCalledOnce()
    {
        // Single suspending write must call write_some and await_ready
        // once and write the data once.
        {
            counting_suspending_stream ws;
            write_now wn(ws);

            results<std::size_t> out{};
            auto coro = [&]() -> task<> {
                std::string_view sv("hello");
                out = co_await wn(make_buffer(sv));
            };
            test::run_blocking()(coro());
            BOOST_TEST(!std::get<0>(out));
            BOOST_TEST_EQ(std::get<1>(out), 5u);
            BOOST_TEST_EQ(ws.write_some_calls, 1);
            BOOST_TEST_EQ(ws.await_ready_calls, 1);
            BOOST_TEST_EQ(ws.sink, "hello");
        }

        // Partial suspending write followed by a second suspending write
        // must await each write_some once.
        {
            counting_suspending_stream ws;
            ws.max_chunk = 3;
            write_now wn(ws);

            results<std::size_t> out{};
            auto coro = [&]() -> task<> {
                std::string_view sv("hello");
                out = co_await wn(make_buffer(sv));
            };
            test::run_blocking()(coro());
            BOOST_TEST(!std::get<0>(out));
            BOOST_TEST_EQ(std::get<1>(out), 5u);
            BOOST_TEST_EQ(ws.write_some_calls, 2);
            BOOST_TEST_EQ(ws.await_ready_calls, 2);
            BOOST_TEST_EQ(ws.sink, "hello");
        }
    }

    void
    testImmediatePartialError()
    {
        // Partial write with error on the ready fast path must count
        // the bytes reported by the failing call.
        {
            immediate_result_stream ws{
                std::make_error_code(std::errc::broken_pipe), 3};
            write_now wn(ws);

            results<std::size_t> out{};
            auto coro = [&]() -> task<> {
                std::string_view sv("hello");
                out = co_await wn(make_buffer(sv));
            };
            test::run_blocking()(coro());
            BOOST_TEST(std::get<0>(out) == std::errc::broken_pipe);
            BOOST_TEST_EQ(std::get<1>(out), 3u);
        }

        // Contingency accompanying the final bytes is treated as
        // success, matching capy::write.
        {
            immediate_result_stream ws{
                std::make_error_code(std::errc::broken_pipe), 5};
            write_now wn(ws);

            results<std::size_t> out{};
            auto coro = [&]() -> task<> {
                std::string_view sv("hello");
                out = co_await wn(make_buffer(sv));
            };
            test::run_blocking()(coro());
            BOOST_TEST(!std::get<0>(out));
            BOOST_TEST_EQ(std::get<1>(out), 5u);
        }
    }

    void
    testRestoresFrameAllocatorOnEntry()
    {
        std::pmr::monotonic_buffer_resource outer_mr;
        std::pmr::monotonic_buffer_resource inner_mr;
        std::pmr::memory_resource* seen_ws = nullptr;
        std::pmr::memory_resource* seen_sus = nullptr;
        std::pmr::memory_resource* outer_after = nullptr;

        tls_recording_stream ws{&seen_ws, &seen_sus};
        auto outer = [&]() -> task<>
        {
            auto inner = [&]() -> task<>
            {
                write_now wn(ws);
                char const data[] = "hello";
                auto [ec, n] = co_await wn(const_buffer(data, 5));
                BOOST_TEST(!ec);
                BOOST_TEST_EQ(n, 5u);
            };
            co_await capy::run(&inner_mr)(inner());
            outer_after = co_await this_coro::frame_allocator;
        };

        int n = 0;
        test_executor ex(n);
        run_async(ex, &outer_mr)(outer());
        BOOST_TEST(seen_ws == &inner_mr);
        BOOST_TEST(seen_sus == &inner_mr);
        BOOST_TEST(outer_after == &outer_mr);

#if BOOST_CAPY_WRITE_NOW_WORKAROUND
        seen_ws = nullptr;
        seen_sus = nullptr;
        set_current_frame_allocator(&outer_mr);
        write_now wn(ws);
        char const data[] = "hello";
        auto op = wn(const_buffer(data, 5));
        await_context env{executor_ref(ex), {}, &inner_mr, nullptr};
        auto next = op.await_suspend(std::noop_coroutine(), &env);
        safe_resume(next);
        auto [ec, bytes] = op.await_resume();
        BOOST_TEST(!ec);
        BOOST_TEST_EQ(bytes, 5u);
        BOOST_TEST(seen_ws == &inner_mr);
        BOOST_TEST(seen_sus == &inner_mr);
        BOOST_TEST(get_current_frame_allocator() == &outer_mr);
        set_current_frame_allocator(nullptr);
#endif
    }

    // Partial immediate writes followed by partial suspending writes
    // must account for every byte across the fast-to-slow transition,
    // including when the transition falls inside a buffer.
    void
    testFastToSlowPartialCounts()
    {
        std::string const a("ab");
        std::string const b("cdefg");
        std::string const c("hij");
        std::array<const_buffer, 4> const bufs{{
            const_buffer(a.data(), a.size()),
            const_buffer(),
            const_buffer(b.data(), b.size()),
            const_buffer(c.data(), c.size())}};

        partial_then_suspend_stream s;
        write_now wn(s);
        for(std::size_t chunk : {1u, 2u, 3u, 4u, 7u, 10u, 11u})
        {
            std::size_t const calls = (10 + chunk - 1) / chunk;
            for(std::size_t ready : {0u, 1u, 2u, 3u, 5u, 100u})
            {
                s.reset(chunk, ready);
                results<std::size_t> out{};
                auto coro = [&]() -> task<> {
                    out = co_await wn(bufs);
                };
                test::run_blocking()(coro());
                BOOST_TEST(!std::get<0>(out));
                BOOST_TEST_EQ(std::get<1>(out), 10u);
                BOOST_TEST_EQ(s.data, "abcdefghij");
                BOOST_TEST_EQ(s.completed, calls);
                BOOST_TEST_EQ(s.suspended,
                    calls > ready ? calls - ready : 0);
            }
        }
    }

    // An error mid-transfer reports the bytes written so far, including
    // those carried by the failing write, whether it fails before, at,
    // or after the first suspension. An error carried with the final
    // bytes is a success. The same write_now then completes a full write.
    void
    testFastToSlowPartialError()
    {
        struct row
        {
            std::size_t ready;
            std::size_t fail_at;
            std::size_t fail_bytes;
            bool failed;
            std::size_t n;
        };
        row const rows[] = {
            {0, 0, 0, true, 0},
            {0, 0, 2, true, 2},
            {3, 1, 0, true, 3},
            {3, 1, 2, true, 5},
            {1, 1, 0, true, 3},
            {1, 1, 2, true, 5},
            {1, 2, 1, true, 7},
            {1, 3, 0, true, 9},
            {2, 3, 1, false, 10},
            {0, 3, 1, false, 10},
        };

        std::string_view const payload("abcdefghij");
        partial_then_suspend_stream s;
        write_now wn(s);
        for(auto const& r : rows)
        {
            s.reset(3, r.ready, r.fail_at, r.fail_bytes);
            results<std::size_t> out{};
            auto coro = [&]() -> task<> {
                out = co_await wn(make_buffer(payload));
            };
            test::run_blocking()(coro());
            if(r.failed)
                BOOST_TEST(std::get<0>(out) == std::errc::broken_pipe);
            else
                BOOST_TEST(!std::get<0>(out));
            BOOST_TEST_EQ(std::get<1>(out), r.n);
            BOOST_TEST_EQ(s.data, std::string(payload.substr(0, r.n)));
            BOOST_TEST_EQ(s.completed, r.fail_at + 1);

            s.reset(3, r.ready);
            test::run_blocking()(coro());
            BOOST_TEST(!std::get<0>(out));
            BOOST_TEST_EQ(std::get<1>(out), 10u);
            BOOST_TEST_EQ(s.data, std::string(payload));
        }
    }

    void
    run()
    {
        testFastToSlowPartialCounts();
        testFastToSlowPartialError();
        testRestoresFrameAllocatorOnEntry();
        testSuspendingWriteCalledOnce();
        testImmediatePartialError();
        testAggregateResult();
        testAwaitSuspendThrows();
        testTeardownOfParkedWriteDestroysChainOnce();
#if !defined(_WIN32)
        testDestroyParentAwaitingWriteTerminates();
#endif
        testTeardownOfReusedFrame();
        testFrameRealloc();
#ifdef NDEBUG
        testOverlapBeforeAwait();
        testOverlapWhileSuspended();
#endif
        testSuspendingWrite();
        testSingleBuffer();
        testEmptyBuffer();
        testBufferArray();
        testBufferPair();
        testLargeData();
        testChunkedWrite();
        testFuseError();
        testFrameReuse();
    }
};

TEST_SUITE(write_now_test, "boost.capy.io.write_now");

} // namespace
} // capy
} // boost
