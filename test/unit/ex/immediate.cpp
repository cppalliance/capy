//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/ex/immediate.hpp>

#include <boost/capy/concept/context_awaitable.hpp>
#include <boost/capy/cond.hpp>
#include <boost/capy/error.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/test/run_blocking.hpp>

#include "test/unit/test_helpers.hpp"

#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

namespace boost {
namespace capy {

static_assert(ContextAwaitable<immediate<>>);
static_assert(ContextAwaitable<immediate<void>>);
static_assert(ContextAwaitable<immediate<int>>);
static_assert(ContextAwaitable<immediate<results<>>>);
static_assert(ContextAwaitable<immediate<results<std::size_t>>>);

struct immediate_test
{
    void
    testAwaitReady()
    {
        // immediate<void> and immediate<> are always ready
        {
            constexpr immediate<void> im{};
            static_assert(im.await_ready());
            BOOST_TEST(im.await_ready());

            constexpr immediate<> im_default{};
            static_assert(im_default.await_ready());
            BOOST_TEST(im_default.await_ready());
        }

        // immediate<int> is always ready
        {
            immediate<int> im{42};
            BOOST_TEST(im.await_ready());
        }

        // immediate<results<>> is always ready
        {
            immediate<results<>> im{{}};
            BOOST_TEST(im.await_ready());
        }

        // immediate<results<std::size_t>> is always ready
        {
            immediate<results<std::size_t>> im{{std::error_code(), 100}};
            BOOST_TEST(im.await_ready());
        }
    }

    void
    testAwaitResume()
    {
        // immediate<void> completes with void
        {
            immediate<void> im{};
            static_assert(std::is_void_v<decltype(im.await_resume())>);
            static_assert(noexcept(im.await_resume()));
            im.await_resume();

            immediate<void> const cim{};
            static_assert(std::is_void_v<decltype(cim.await_resume())>);
            static_assert(noexcept(cim.await_resume()));
            cim.await_resume();
        }

        // immediate<int> returns value
        {
            immediate<int> im{42};
            BOOST_TEST_EQ(im.await_resume(), 42);
        }

        // immediate<std::string> returns value
        {
            immediate<std::string> im{"hello"};
            BOOST_TEST_EQ(im.await_resume(), "hello");
        }

        // immediate<results<>> returns result
        {
            immediate<results<>> im{{}};
            auto r = im.await_resume();
            BOOST_TEST(!std::get<0>(r));
        }

        // immediate<results<std::size_t>> returns result with value
        {
            immediate<results<std::size_t>> im{{std::error_code(), 42}};
            auto r = im.await_resume();
            BOOST_TEST(!std::get<0>(r));
            BOOST_TEST_EQ(std::get<1>(r), 42u);
        }
    }

    void
    testCoAwait()
    {
        // co_await immediate<void>
        {
            bool reached = false;
            auto coro = [&]() -> task<void> {
                co_await immediate<void>{};
                co_await immediate<>{};
                reached = true;
            };
            test::run_blocking()(coro());
            BOOST_TEST(reached);
        }

        // co_await immediate<int>
        {
            auto coro = []() -> task<int> {
                co_return co_await immediate<int>{42};
            };
            int result{};
            test::run_blocking([&](int v) { result = v; })(coro());
            BOOST_TEST_EQ(result, 42);
        }

        // co_await immediate<results<std::size_t>>
        {
            auto coro = []() -> task<results<std::size_t>> {
                co_return co_await immediate<results<std::size_t>>{{std::error_code(), 100}};
            };
            results<std::size_t> result{};
            test::run_blocking([&](results<std::size_t> v) { result = v; })(coro());
            BOOST_TEST(!std::get<0>(result));
            BOOST_TEST_EQ(std::get<1>(result), 100u);
        }

        // Structured binding with co_await
        {
            auto coro = []() -> task<std::size_t> {
                auto [ec, n] = co_await immediate<results<std::size_t>>{{std::error_code(), 50}};
                if(ec)
                    co_return 0;
                co_return n;
            };
            std::size_t result{};
            test::run_blocking([&](std::size_t v) { result = v; })(coro());
            BOOST_TEST_EQ(result, 50u);
        }
    }

    void
    testReadyVoid()
    {
        // ready() creates successful void result
        {
            auto im = ready();
            BOOST_TEST(im.await_ready());
            auto r = im.await_resume();
            BOOST_TEST(!std::get<0>(r));
        }

        // co_await ready()
        {
            auto coro = []() -> task<bool> {
                auto [ec] = co_await ready();
                co_return !ec;
            };
            bool result{};
            test::run_blocking([&](bool v) { result = v; })(coro());
            BOOST_TEST(result);
        }
    }

    void
    testReadySingleValue()
    {
        // ready(T1) creates successful single-value result
        {
            auto im = ready(std::size_t{42});
            BOOST_TEST(im.await_ready());
            auto r = im.await_resume();
            BOOST_TEST(!std::get<0>(r));
            BOOST_TEST_EQ(std::get<1>(r), 42u);
        }

        // co_await ready(n)
        {
            auto coro = []() -> task<std::size_t> {
                auto [ec, n] = co_await ready(std::size_t{100});
                if(ec)
                    co_return 0;
                co_return n;
            };
            std::size_t result{};
            test::run_blocking([&](std::size_t v) { result = v; })(coro());
            BOOST_TEST_EQ(result, 100u);
        }
    }

    void
    testReadyTwoValues()
    {
        // ready(T1, T2) creates successful two-value result
        {
            auto im = ready(42, 3.14);
            BOOST_TEST(im.await_ready());
            auto r = im.await_resume();
            BOOST_TEST(!std::get<0>(r));
            BOOST_TEST_EQ(std::get<1>(r), 42);
            BOOST_TEST_EQ(std::get<2>(r), 3.14);
        }

        // co_await ready(a, b)
        {
            auto coro = []() -> task<double> {
                auto [ec, a, b] = co_await ready(10, 2.5);
                if(ec)
                    co_return 0.0;
                co_return a * b;
            };
            double result{};
            test::run_blocking([&](double v) { result = v; })(coro());
            BOOST_TEST_EQ(result, 25.0);
        }
    }

    void
    testReadyThreeValues()
    {
        // ready(T1, T2, T3) creates successful three-value result
        {
            auto im = ready(1, 2, 3);
            BOOST_TEST(im.await_ready());
            auto r = im.await_resume();
            BOOST_TEST(!std::get<0>(r));
            BOOST_TEST_EQ(std::get<1>(r), 1);
            BOOST_TEST_EQ(std::get<2>(r), 2);
            BOOST_TEST_EQ(std::get<3>(r), 3);
        }

        // co_await ready(a, b, c)
        {
            auto coro = []() -> task<int> {
                auto [ec, a, b, c] = co_await ready(10, 20, 30);
                if(ec)
                    co_return 0;
                co_return a + b + c;
            };
            int result{};
            test::run_blocking([&](int v) { result = v; })(coro());
            BOOST_TEST_EQ(result, 60);
        }
    }

    void
    testReadyWithError()
    {
        // ready(ec) creates failed void result
        {
            auto ec = make_error_code(std::errc::invalid_argument);
            auto im = ready(ec);
            BOOST_TEST(im.await_ready());
            auto r = im.await_resume();
            BOOST_TEST(std::get<0>(r));
        }

        // ready(ec, T1) creates failed single-value result
        {
            auto ec = make_error_code(std::errc::invalid_argument);
            auto im = ready(ec, std::size_t{0});
            BOOST_TEST(im.await_ready());
            auto r = im.await_resume();
            BOOST_TEST(std::get<0>(r));
            BOOST_TEST_EQ(std::get<1>(r), 0u);
        }

        // ready(ec, T1, T2) creates failed two-value result
        {
            auto ec = make_error_code(std::errc::invalid_argument);
            auto im = ready(ec, 0, 0.0);
            auto r = im.await_resume();
            BOOST_TEST(std::get<0>(r));
        }

        // ready(ec, T1, T2, T3) creates failed three-value result
        {
            auto ec = make_error_code(std::errc::invalid_argument);
            auto im = ready(ec, 0, 0, 0);
            auto r = im.await_resume();
            BOOST_TEST(std::get<0>(r));
        }

        // co_await with error
        {
            auto coro = []() -> task<std::size_t> {
                auto ec = make_error_code(std::errc::invalid_argument);
                auto [err, n] = co_await ready(ec, std::size_t{0});
                if(err)
                    co_return 999;
                co_return n;
            };
            std::size_t result{};
            test::run_blocking([&](std::size_t v) { result = v; })(coro());
            BOOST_TEST_EQ(result, 999u);
        }
    }

    template<class T>
    static constexpr bool can_ready = requires(T t) { ready(t); };

    void
    testReadyWithErrorEnum()
    {
        // An error code enum selects the error overloads
        {
            auto im = ready(error::eof);
            static_assert(std::is_same_v<
                decltype(im), immediate<results<>>>);
            auto r = im.await_resume();
            BOOST_TEST(std::get<0>(r) == error::eof);
        }

        {
            auto im = ready(error::eof, std::size_t{0});
            static_assert(std::is_same_v<
                decltype(im), immediate<results<std::size_t>>>);
            auto r = im.await_resume();
            BOOST_TEST(std::get<0>(r) == error::eof);
            BOOST_TEST_EQ(std::get<1>(r), 0u);
        }

        {
            auto im = ready(error::eof, 1, 2);
            static_assert(std::is_same_v<
                decltype(im), immediate<results<int, int>>>);
            BOOST_TEST(std::get<0>(im.await_resume()) == error::eof);
        }

        {
            auto im = ready(error::eof, 1, 2, 3);
            static_assert(std::is_same_v<
                decltype(im), immediate<results<int, int, int>>>);
            BOOST_TEST(std::get<0>(im.await_resume()) == error::eof);
        }

        // An error condition enum is not a value, and no error_code
        // conversion exists for it
        static_assert(!can_ready<std::errc>);
        static_assert(!can_ready<cond>);
    }

    void
    testWriteSinkPattern()
    {
        // Simulate WriteSink adapter pattern
        struct mock_sync_parser
        {
            std::size_t total_ = 0;
            bool complete_ = false;

            std::error_code
            write(std::size_t n)
            {
                total_ += n;
                return {};
            }

            void finish() { complete_ = true; }
            bool is_complete() const { return complete_; }
        };

        struct parser_write_sink
        {
            mock_sync_parser& pr_;

            immediate<results<std::size_t>>
            write(std::size_t n)
            {
                auto ec = pr_.write(n);
                if(ec)
                    return ready(ec, std::size_t{0});
                return ready(n);
            }

            immediate<results<>>
            write_eof()
            {
                pr_.finish();
                if(!pr_.is_complete())
                    return ready(make_error_code(
                        std::errc::invalid_argument));
                return ready();
            }
        };

        // Use the adapter
        {
            mock_sync_parser parser;
            parser_write_sink sink{parser};

            auto coro = [&]() -> task<std::size_t> {
                auto [ec1, n1] = co_await sink.write(10);
                if(ec1)
                    co_return 0;

                auto [ec2, n2] = co_await sink.write(20);
                if(ec2)
                    co_return 0;

                auto [ec3] = co_await sink.write_eof();
                if(ec3)
                    co_return 0;

                co_return n1 + n2;
            };

            std::size_t result{};
            test::run_blocking([&](std::size_t v) { result = v; })(coro());
            BOOST_TEST_EQ(result, 30u);
            BOOST_TEST_EQ(parser.total_, 30u);
            BOOST_TEST(parser.is_complete());
        }
    }

    void
    testVoidSyncSinkPattern()
    {
        struct sync_sink
        {
            std::string out_;
            int flushes_ = 0;

            void write(std::string_view sv) { out_.append(sv); }
            void flush() { ++flushes_; }
        };

        struct async_over_sync
        {
            sync_sink* sink_;

            immediate<void> write(std::string_view sv)
            {
                sink_->write(sv);
                return {};
            }

            immediate<void> flush()
            {
                sink_->flush();
                return {};
            }
        };

        sync_sink raw;
        async_over_sync wrapped{&raw};

        auto render = [&](async_over_sync& sk) -> task<void> {
            co_await sk.write("hello, ");
            co_await sk.write("world");
            co_await sk.flush();
        };

        test::run_blocking()(render(wrapped));
        BOOST_TEST_EQ(raw.out_, "hello, world");
        BOOST_TEST_EQ(raw.flushes_, 1);
    }

    void
    testContextAwaitableProtocol()
    {
        // Test await_suspend with executor (ContextAwaitable protocol)
        {
            int dispatch_count = 0;
            test_executor ex(dispatch_count);

            immediate<void> vim{};
            await_context venv{ex, {}};
            BOOST_TEST(vim.await_suspend(std::noop_coroutine(), &venv) ==
                std::noop_coroutine());
            BOOST_TEST_EQ(dispatch_count, 0);

            immediate<int> im{42};
            BOOST_TEST(im.await_ready());

            // Even though we call await_suspend, it returns noop
            // because the result is already ready
            await_context env{ex, {}};
            auto result = im.await_suspend(
                std::noop_coroutine(),
                &env);
            BOOST_TEST(result == std::noop_coroutine());

            // Executor was not used since we're already ready
            BOOST_TEST_EQ(dispatch_count, 0);
        }
    }

    void
    testMoveSemantics()
    {
        // Move-only types work
        {
            struct move_only
            {
                int value;
                move_only(int v) : value(v) {}
                move_only(move_only&&) = default;
                move_only& operator=(move_only&&) = default;
                move_only(move_only const&) = delete;
                move_only& operator=(move_only const&) = delete;
            };

            immediate<move_only> im{move_only{42}};
            auto result = im.await_resume();
            BOOST_TEST_EQ(result.value, 42);
        }
    }

    void
    testThrowingCopy()
    {
        // The user-declared copy constructor suppresses the implicit
        // move, so await_resume copies.
        struct copy_only
        {
            int value;
            copy_only(int v) : value(v) {}
            copy_only(copy_only const&)
                : value(0)
            {
                throw_test_exception_opaque("copy");
            }
            copy_only& operator=(copy_only const&) = default;
        };

        static_assert(!std::is_nothrow_move_constructible_v<copy_only>);
        static_assert(!noexcept(
            std::declval<immediate<copy_only>&>().await_resume()));
        static_assert(noexcept(
            std::declval<immediate<int>&>().await_resume()));
        static_assert(noexcept(
            std::declval<immediate<std::string>&>().await_resume()));

        auto coro = []() -> task<int> {
            auto c = co_await immediate<copy_only>{copy_only{42}};
            co_return c.value;
        };
        bool caught = false;
        try
        {
            test::run_blocking()(coro());
        }
        catch(test_exception const&)
        {
            caught = true;
        }
        BOOST_TEST(caught);
    }

    void
    run()
    {
        testAwaitReady();
        testAwaitResume();
        testCoAwait();
        testReadyVoid();
        testReadySingleValue();
        testReadyTwoValues();
        testReadyThreeValues();
        testReadyWithError();
        testReadyWithErrorEnum();
        testWriteSinkPattern();
        testVoidSyncSinkPattern();
        testContextAwaitableProtocol();
        testMoveSemantics();
        testThrowingCopy();
    }
};

TEST_SUITE(
    immediate_test,
    "boost.capy.immediate");

} // capy
} // boost
