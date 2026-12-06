//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/ex/any_executor.hpp>

#include <boost/capy/concept/executor.hpp>
#include <boost/capy/ex/thread_pool.hpp>

#include "test_suite.hpp"

#include <atomic>
#include <chrono>
#include <thread>

namespace boost {
namespace capy {

namespace {

// Verify Executor concept at compile time
static_assert(Executor<any_executor>,
    "any_executor must satisfy Executor concept");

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
    void post(coro_chain&&) const { }
};

static_assert(Executor<counting_executor>);

} // namespace

struct any_executor_test
{
    void
    testConstruct()
    {
        // Default construct
        {
            any_executor ex;
            BOOST_TEST(!ex);
        }

        // Construct from executor
        {
            thread_pool pool(1);
            auto executor = pool.get_executor();
            any_executor ex(executor);
            BOOST_TEST(static_cast<bool>(ex));
        }
    }

    void
    testCopy()
    {
        thread_pool pool(1);
        auto executor = pool.get_executor();
        any_executor ex1(executor);

        // Copy construction
        auto ex2 = ex1;
        BOOST_TEST(ex1 == ex2);

        // Copy assignment
        any_executor ex3;
        ex3 = ex1;
        BOOST_TEST(ex1 == ex3);
    }

    void
    testMove()
    {
        thread_pool pool(1);
        auto executor = pool.get_executor();
        any_executor ex1(executor);

        // Move construction - source should remain valid
        any_executor ex2(std::move(ex1));
        BOOST_TEST(static_cast<bool>(ex2));
        BOOST_TEST(static_cast<bool>(ex1)); // No moved-from state
        BOOST_TEST(ex1 == ex2);

        // Move assignment - source should remain valid
        any_executor ex3;
        ex3 = std::move(ex2);
        BOOST_TEST(static_cast<bool>(ex3));
        BOOST_TEST(static_cast<bool>(ex2)); // No moved-from state
        BOOST_TEST(ex2 == ex3);
    }

    void
    testEquality()
    {
        thread_pool pool1(1);
        thread_pool pool2(1);
        auto executor1 = pool1.get_executor();
        auto executor2 = pool2.get_executor();

        any_executor ex1(executor1);
        any_executor ex2(executor1);  // Same underlying executor
        any_executor ex3(executor2);  // Different underlying executor
        any_executor ex4;             // Empty

        BOOST_TEST(ex1 == ex2);
        BOOST_TEST(!(ex1 == ex3));

        // Empty comparisons
        any_executor ex5;
        BOOST_TEST(ex4 == ex5);       // Both empty
        BOOST_TEST(!(ex1 == ex4));    // Non-empty vs empty

        // Different wrapped types take the target_type mismatch path.
        counting_context cctx;
        any_executor ex6(counting_executor{cctx});
        BOOST_TEST(!(ex1 == ex6));
    }

    void
    testWorkTracking()
    {
        // on_work_started/on_work_finished forward through the
        // type-erased impl to the wrapped executor.
        counting_context ctx;
        counting_executor under(ctx);
        any_executor ex(under);

        BOOST_TEST_EQ(ctx.work, 0);
        ex.on_work_started();
        BOOST_TEST_EQ(ctx.work, 1);
        ex.on_work_finished();
        BOOST_TEST_EQ(ctx.work, 0);
    }

    void
    testTarget()
    {
        // Empty: both overloads return nullptr
        {
            any_executor ex;
            any_executor const& cex = ex;
            BOOST_TEST(ex.target<counting_executor>() == nullptr);
            BOOST_TEST(cex.target<counting_executor>() == nullptr);
        }

        // Matching type: points at the stored copy, not the original
        {
            counting_context ctx;
            counting_executor under(ctx);
            any_executor ex(under);
            any_executor const& cex = ex;

            counting_executor* p = ex.target<counting_executor>();
            counting_executor const* cp = cex.target<counting_executor>();
            BOOST_TEST(p != nullptr);
            BOOST_TEST(p == cp);
            BOOST_TEST(p != &under);
            BOOST_TEST(*p == under);
        }

        // cv-qualified request finds the same object
        {
            counting_context ctx;
            any_executor ex(counting_executor{ctx});
            counting_executor const* p =
                ex.target<counting_executor const>();
            BOOST_TEST(p != nullptr);
            BOOST_TEST(p == ex.target<counting_executor>());
        }

        // Mismatched type returns nullptr
        {
            thread_pool pool(1);
            any_executor ex(pool.get_executor());
            BOOST_TEST(ex.target<counting_executor>() == nullptr);
            BOOST_TEST(ex.target<thread_pool::executor_type>() != nullptr);
        }

        // A non-executor type compiles and returns nullptr
        {
            thread_pool pool(1);
            any_executor ex(pool.get_executor());
            any_executor const& cex = ex;
            BOOST_TEST(ex.target<int>() == nullptr);
            BOOST_TEST(cex.target<int>() == nullptr);
        }

        // Same type, different contexts: target() tells them apart
        {
            thread_pool pool1(1);
            thread_pool pool2(1);
            any_executor ex1(pool1.get_executor());
            any_executor ex2(pool2.get_executor());
            BOOST_TEST(*ex1.target<thread_pool::executor_type>() ==
                pool1.get_executor());
            BOOST_TEST(*ex2.target<thread_pool::executor_type>() ==
                pool2.get_executor());
        }

        // Copies share one stored executor
        {
            counting_context ctx;
            any_executor ex1(counting_executor{ctx});
            any_executor ex2 = ex1;
            BOOST_TEST(ex1.target<counting_executor>() ==
                ex2.target<counting_executor>());
        }

        // Copies share: a write through one is seen by all
        {
            counting_context ctx1;
            counting_context ctx2;
            any_executor ex1(counting_executor{ctx1});
            any_executor ex2 = ex1;
            ex1.target<counting_executor>()->ctx_ = &ctx2;
            BOOST_TEST(&ex2.context() == &ctx2);
        }
    }

    void
    testContext()
    {
        thread_pool pool(1);
        auto executor = pool.get_executor();
        any_executor ex(executor);

        // context() should return the same reference as the underlying executor
        BOOST_TEST(&ex.context() == &executor.context());
    }

    void
    testDispatch()
    {
        thread_pool pool(1);
        auto executor = pool.get_executor();
        any_executor ex(executor);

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
        any_executor ex(executor);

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
        any_executor ex(executor);

        for(int i = 0; i < N; ++i)
        {
            ex.post(coros[i].take_chain());
        }

        BOOST_TEST(wait_for([&]{ return counter.load() >= N; }));
        BOOST_TEST_EQ(counter.load(), N);
    }

    void
    testSharedOwnership()
    {
        std::atomic<int> counter{0};

        auto coro1 = make_counter_coro(counter);
        auto coro2 = make_counter_coro(counter);
        auto coro3 = make_counter_coro(counter);

        thread_pool pool(1);
        auto executor = pool.get_executor();

        // Create any_executor and make copies
        any_executor ex1(executor);
        any_executor ex2 = ex1;
        any_executor ex3 = ex1;

        // All should be equal
        BOOST_TEST(ex1 == ex2);
        BOOST_TEST(ex2 == ex3);

        // Post through different copies
        ex1.post(coro1.take_chain());
        ex2.post(coro2.take_chain());
        ex3.post(coro3.take_chain());

        BOOST_TEST(wait_for([&]{ return counter.load() >= 3; }));
        BOOST_TEST_EQ(counter.load(), 3);
    }

    void
    testNonExecutorNotConstructible()
    {
        static_assert(!std::is_constructible_v<any_executor, int>);
        static_assert(!std::is_convertible_v<int, any_executor>);
        static_assert(!std::is_constructible_v<any_executor, std::string>);
        static_assert(!std::is_convertible_v<std::string, any_executor>);
    }

    void
    run()
    {
        testNonExecutorNotConstructible();
        testConstruct();
        testCopy();
        testMove();
        testEquality();
        testWorkTracking();
        testTarget();
        testContext();
        testDispatch();
        testPost();
        testMultiplePost();
        testSharedOwnership();
    }
};

TEST_SUITE(
    any_executor_test,
    "boost.capy.any_executor");

} // capy
} // boost
