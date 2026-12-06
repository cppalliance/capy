//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#include <boost/capy/concept/context_awaitable.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/detail/await_suspend_helper.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/ex/root_promise_base.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/thread_pool.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/test/run_blocking.hpp>

#include "test/unit/test_helpers.hpp"

#include <coroutine>
#include <latch>
#include <memory>
#include <optional>

namespace boost {
namespace capy {

namespace {

struct test_cb_node : frame_cb
{
    void* data = nullptr;

    static void BOOST_CAPY_CORO_ABI set_true_resume(frame_cb* p)
    {
        *static_cast<bool*>(static_cast<test_cb_node*>(p)->data) = true;
    }

    static void BOOST_CAPY_CORO_ABI noop(frame_cb*)
    {
    }

    static void BOOST_CAPY_CORO_ABI set_true_destroy(frame_cb* p)
    {
        *static_cast<bool*>(static_cast<test_cb_node*>(p)->data) = true;
    }

    static void BOOST_CAPY_CORO_ABI set_42_resume(frame_cb* p)
    {
        *static_cast<int*>(static_cast<test_cb_node*>(p)->data) = 42;
    }
};

struct callback_root_probe : root_work_base<callback_root_probe>
{
    std::optional<task<int>> t_;
    int* out_ = nullptr;
    int* abandoned_ = nullptr;

    callback_root_probe(task<int>&& t, int& out, int& ab)
        : t_(std::move(t))
        , out_(&out)
        , abandoned_(&ab)
    {
    }

    void start(executor_ref ex)
    {
        auto h = this->bind_chain(ex);
        auto next = t_->await_suspend(h, &this->env_);
        if(next != std::noop_coroutine())
            next.resume();
    }

    void on_resume()
    {
        *out_ = t_->await_resume();
    }

    void on_abandon() noexcept
    {
        ++*abandoned_;
        t_.reset();
    }
};

} // namespace

struct frame_cb_test
{
    void
    testResumeCallsFunctionPointer()
    {
        bool called = false;
        test_cb_node cb;
        cb.resume = &test_cb_node::set_true_resume;
        cb.destroy = &test_cb_node::noop;
        cb.data = &called;

        to_coroutine_handle(cb).resume();
        BOOST_TEST(called);
    }

    void
    testDestroyIsNoOp()
    {
        bool destroy_called = false;
        test_cb_node cb;
        cb.resume = &test_cb_node::noop;
        cb.destroy = &test_cb_node::set_true_destroy;
        cb.data = &destroy_called;

        to_coroutine_handle(cb).destroy();
        BOOST_TEST(destroy_called);
    }

    void
    testDataPointerPassedThrough()
    {
        int value = 0;
        test_cb_node cb;
        cb.resume = &test_cb_node::set_42_resume;
        cb.destroy = &test_cb_node::noop;
        cb.data = &value;

        to_coroutine_handle(cb).resume();
        BOOST_TEST_EQ(value, 42);
    }

    void
    testRootWorkBaseResumeAndAbandon()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);

        // 1. Normal completion through root_work_base
        {
            int out = 0, ab = 0;
            auto body = []() -> task<int> { co_return 77; };
            callback_root_probe probe(body(), out, ab);
            probe.start(ex);
            BOOST_TEST_EQ(out, 77);
            BOOST_TEST_EQ(ab, 0);
        }

        // 2. Abandonment through root_work_base unwinds inner task
        {
            int out = 0, ab = 0, child_down = 0;
            parked slot;
            auto body = [](parked* s, destroy_count_t) -> task<int>
            {
                co_await park_awaitable{s};
                co_return 11;
            };
            callback_root_probe probe(
                body(&slot, destroy_count_t(child_down)), out, ab);
            probe.start(ex);
            BOOST_TEST(slot);
            BOOST_TEST_EQ(child_down, 0);

            slot.reset();
            pump(q);
            BOOST_TEST_EQ(out, 0);
            BOOST_TEST_EQ(ab, 1);
            BOOST_TEST_EQ(child_down, 1);
        }
    }

    // ContextAwaitable that resumes synchronously and returns a value
    struct sync_awaitable
    {
        int value;

        bool await_ready() const noexcept
        {
            return false;
        }

        std::coroutine_handle<>
        await_suspend(
            std::coroutine_handle<> h,
            await_context const*) noexcept
        {
            return h;
        }

        results<int> await_resume() noexcept
        {
            return {std::error_code{}, value};
        }
    };

    static_assert(ContextAwaitable<sync_awaitable>);

    static task<int>
    await_sync(int v)
    {
        auto [ec, result] = co_await sync_awaitable{v};
        co_return result;
    }

    void
    testWithContextAwaitable()
    {
        int result = 0;
        test::run_blocking(
            [&](int v) { result = v; })(
            await_sync(99));
        BOOST_TEST_EQ(result, 99);
    }

    // ContextAwaitable that posts to executor (async resume)
    struct async_awaitable
    {
        int value;

        bool await_ready() const noexcept
        {
            return false;
        }

        std::coroutine_handle<>
        await_suspend(
            std::coroutine_handle<> h,
            await_context const* env) noexcept
        {
            env->executor.post(env->park(h));
            return std::noop_coroutine();
        }

        results<int> await_resume() noexcept
        {
            return {std::error_code{}, value};
        }
    };

    static_assert(ContextAwaitable<async_awaitable>);

    static task<int>
    await_async(int v)
    {
        auto [ec, result] = co_await async_awaitable{v};
        co_return result;
    }

    void
    testWithAsyncAwaitable()
    {
        auto pool = std::make_unique<thread_pool>(1);
        auto ex = pool->get_executor();
        std::latch done(1);
        int result = 0;

        run_async(ex,
            [&](int v) {
                result = v;
                done.count_down();
            },
            [&](std::exception_ptr) {
                done.count_down();
            })(await_async(99));

        done.wait();
        BOOST_TEST_EQ(result, 99);
    }

    void
    run()
    {
        testResumeCallsFunctionPointer();
        testDestroyIsNoOp();
        testDataPointerPassedThrough();
        testRootWorkBaseResumeAndAbandon();
        testWithContextAwaitable();
        testWithAsyncAwaitable();
    }
};

TEST_SUITE(frame_cb_test, "capy.frame_cb");

} // capy
} // boost
