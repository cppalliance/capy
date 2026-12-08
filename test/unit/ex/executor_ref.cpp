//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/ex/executor_ref.hpp>

#include <boost/capy/concept/executor.hpp>
#include <boost/capy/ex/thread_pool.hpp>
#include <boost/capy/test/run_blocking.hpp>

#include "test_suite.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <thread>
#include <type_traits>

static_assert(
    sizeof(boost::capy::detail::executor_vtable) == 7 * sizeof(void*));
static_assert(
    offsetof(boost::capy::detail::executor_vtable, equals) == 5 * sizeof(void*));
static_assert(
    offsetof(boost::capy::detail::executor_vtable, type_id) == 6 * sizeof(void*));
static_assert(
    sizeof(boost::capy::executor_ref) == 2 * sizeof(void*));

namespace boost {
namespace capy {

namespace {

// Helper to wait for a condition with timeout
template<class Pred>
bool wait_for(Pred pred, std::chrono::milliseconds timeout = std::chrono::milliseconds(5000))
{
    auto start = std::chrono::steady_clock::now();
    while(!pred())
    {
        if(std::chrono::steady_clock::now() - start > timeout)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// Simple test coroutine that increments a counter
struct counter_coro
{
    struct promise_type
    {
        std::atomic<int>* counter;
        chain_state chain_;

        counter_coro
        get_return_object() noexcept
        {
            auto h = std::coroutine_handle<promise_type>::from_promise(*this);
            chain_.bind_root(h);
            chain_.arm_root();
            return counter_coro{h};
        }

        std::suspend_always
        initial_suspend() noexcept
        {
            return {};
        }

        std::suspend_never
        final_suspend() noexcept
        {
            return {};
        }

        void
        return_void() noexcept
        {
        }

        void
        unhandled_exception()
        {
            std::terminate();
        }
    };

    std::coroutine_handle<promise_type> h_;

    ~counter_coro()
    {
        if(h_)
            h_.destroy();
    }

    counter_coro(counter_coro&& other) noexcept
        : h_(other.h_)
    {
        other.h_ = nullptr;
    }

    counter_coro& operator=(counter_coro&& other) noexcept
    {
        if(h_)
            h_.destroy();
        h_ = other.h_;
        other.h_ = nullptr;
        return *this;
    }

    std::coroutine_handle<void>
    handle() const noexcept
    {
        return h_;
    }

    void
    release() noexcept
    {
        h_ = nullptr;
    }

    coro_chain
    take_chain() noexcept
    {
        auto h = std::exchange(h_, nullptr);
        return coro_chain::from_address(&h.promise().chain_);
    }

private:
    explicit counter_coro(std::coroutine_handle<promise_type> h)
        : h_(h)
    {
    }
};

// Creates a coroutine that increments counter
inline counter_coro
make_counter_coro(std::atomic<int>& counter)
{
    return [](std::atomic<int>* counter) -> counter_coro {
        ++(*counter);
        co_return;
    }(&counter);
}

// Executor whose work-tracking hooks are observable, so tests can
// confirm on_work_started/on_work_finished forward through the wrapper.
struct counting_context : execution_context
{
    int work = 0;
};

struct counting_executor
{
    counting_context* ctx_ = nullptr;

    counting_executor() = default;
    explicit counting_executor(counting_context& ctx) noexcept : ctx_(&ctx) {}

    bool operator==(counting_executor const& other) const noexcept
    {
        return ctx_ == other.ctx_;
    }
    execution_context& context() const noexcept { return *ctx_; }
    void on_work_started() const noexcept { ++ctx_->work; }
    void on_work_finished() const noexcept { --ctx_->work; }
    std::coroutine_handle<> dispatch(coro_chain&& c) const { return c.release_handle(); }
    void post(work_item&&) const { }
};

static_assert(Executor<counting_executor>);

} // namespace

struct executor_ref_test
{
    void
    testConstruct()
    {
        // Default construct
        {
            executor_ref ex;
            BOOST_TEST(!ex);
        }

        // Construct from executor
        {
            thread_pool pool(1);
            auto executor = pool.get_executor();
            executor_ref ex(executor);
            BOOST_TEST(static_cast<bool>(ex));
        }
    }

    void
    testCopy()
    {
        thread_pool pool(1);
        auto executor = pool.get_executor();
        executor_ref ex1(executor);

        // Copy construction
        auto ex2 = ex1;
        BOOST_TEST(ex1 == ex2);

        // Copy assignment
        executor_ref ex3;
        ex3 = ex1;
        BOOST_TEST(ex1 == ex3);
    }

    void
    testEquality()
    {
        thread_pool pool1(1);
        thread_pool pool2(1);
        auto executor1 = pool1.get_executor();
        auto executor2 = pool2.get_executor();

        executor_ref ex1(executor1);
        executor_ref ex2(executor1);  // Same underlying executor
        executor_ref ex3(executor2);  // Different underlying executor

        BOOST_TEST(ex1 == ex2);
        BOOST_TEST(!(ex1 == ex3));

        // Different executor types compare unequal via the vtable
        // mismatch path, without invoking the per-type equals thunk.
        test::blocking_context bctx;
        auto ie = bctx.get_executor();
        executor_ref ex4(ie);
        BOOST_TEST(!(ex1 == ex4));
    }

    void
    testWorkTracking()
    {
        // on_work_started/on_work_finished forward through the vtable
        // thunks to the wrapped executor.
        counting_context ctx;
        counting_executor under(ctx);
        executor_ref ex(under);

        BOOST_TEST_EQ(ctx.work, 0);
        ex.on_work_started();
        BOOST_TEST_EQ(ctx.work, 1);
        ex.on_work_finished();
        BOOST_TEST_EQ(ctx.work, 0);
    }

    void
    testDispatch()
    {
        thread_pool pool(1);
        auto executor = pool.get_executor();
        executor_ref ex(executor);

        std::atomic<int> counter{0};
        auto coro = make_counter_coro(counter);
        ex.dispatch(coro.take_chain());

        BOOST_TEST(wait_for([&]{ return counter.load() >= 1; }));
        BOOST_TEST_EQ(counter.load(), 1);
    }

    void
    testPost()
    {
        thread_pool pool(1);
        auto executor = pool.get_executor();
        executor_ref ex(executor);

        std::atomic<int> counter{0};
        auto coro = make_counter_coro(counter);
        ex.post(coro.take_chain());

        BOOST_TEST(wait_for([&]{ return counter.load() >= 1; }));
        BOOST_TEST_EQ(counter.load(), 1);
    }

    void
    testMultiplePost()
    {
        std::atomic<int> counter{0};
        constexpr int N = 10;

        counter_coro coros[N] = {
            make_counter_coro(counter),
            make_counter_coro(counter),
            make_counter_coro(counter),
            make_counter_coro(counter),
            make_counter_coro(counter),
            make_counter_coro(counter),
            make_counter_coro(counter),
            make_counter_coro(counter),
            make_counter_coro(counter),
            make_counter_coro(counter),
        };

        thread_pool pool(2);
        auto executor = pool.get_executor();
        executor_ref ex(executor);

        for(int i = 0; i < N; ++i)
        {
            ex.post(coros[i].take_chain());
        }

        BOOST_TEST(wait_for([&]{ return counter.load() >= N; }));
        BOOST_TEST_EQ(counter.load(), N);
    }

    void
    testTarget()
    {
        thread_pool pool(1);
        auto executor = pool.get_executor();
        executor_ref ex(executor);

        // Matching type returns non-null. The executor was taken by
        // const reference, so only const access is handed out.
        auto* p = ex.target<thread_pool::executor_type>();
        static_assert(std::is_same_v<
            decltype(p), thread_pool::executor_type const*>);
        BOOST_TEST_NE(p, nullptr);
        BOOST_TEST(p == &executor);

        executor_ref const& cex = ex;
        auto* cp = cex.target<thread_pool::executor_type>();
        BOOST_TEST_EQ(cp, p);

        // Wrong type returns nullptr
        test::blocking_context bctx;
        auto ie = bctx.get_executor();
        executor_ref ex2(ie);
        BOOST_TEST_EQ(
            ex2.target<thread_pool::executor_type>(),
            nullptr);

        // Wrong type through a const reference returns nullptr.
        executor_ref const& cex2 = ex2;
        BOOST_TEST_EQ(
            cex2.target<thread_pool::executor_type>(),
            nullptr);

        // Empty returns nullptr
        executor_ref empty;
        executor_ref const& cempty = empty;
        BOOST_TEST_EQ(
            empty.target<thread_pool::executor_type>(),
            nullptr);
        BOOST_TEST_EQ(
            cempty.target<thread_pool::executor_type>(),
            nullptr);

        static_assert(noexcept(
            empty.target<thread_pool::executor_type>()));
        static_assert(noexcept(
            cempty.target<thread_pool::executor_type>()));
    }

    void
    run()
    {
        testConstruct();
        testCopy();
        testEquality();
        testWorkTracking();
        testDispatch();
        testPost();
        testMultiplePost();
        testTarget();
    }
};

TEST_SUITE(
    executor_ref_test,
    "boost.capy.executor_ref");

} // capy
} // boost
