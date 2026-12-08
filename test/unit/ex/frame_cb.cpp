//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/ex/frame_cb.hpp>

#include <boost/capy/concept/context_awaitable.hpp>
#include <boost/capy/detail/await_suspend_helper.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/ex/root_promise_base.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/thread_pool.hpp>
#include <boost/capy/ex/work.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/test/run_blocking.hpp>

#include "test/unit/test_helpers.hpp"

#include <coroutine>
#include <latch>
#include <memory>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace boost {
namespace capy {

namespace {

static_assert(sizeof(frame_cb) == 2 * sizeof(void*));
static_assert(std::is_standard_layout_v<frame_cb>);
static_assert(!std::is_base_of_v<frame_cb, work_node>);
static_assert(!std::is_default_constructible_v<frame_cb>);
static_assert(!std::is_copy_constructible_v<frame_cb>);
static_assert(!std::is_copy_assignable_v<frame_cb>);
static_assert(!std::is_move_constructible_v<frame_cb>);
static_assert(!std::is_move_assignable_v<frame_cb>);
static_assert(!std::is_destructible_v<frame_cb>);

struct test_cb_node : frame_cb
{
    void* data = nullptr;

    template<void (*Resume)(frame_cb*), void (*Destroy)(frame_cb*) noexcept>
    explicit test_cb_node(
        frame_cb_target<Resume, Destroy> target,
        void* d = nullptr) noexcept
        : frame_cb(target)
        , data(d)
    {
    }

    static void set_true_resume(frame_cb* p)
    {
        *static_cast<bool*>(static_cast<test_cb_node*>(p)->data) = true;
    }

    static void noop(frame_cb*) noexcept
    {
    }

    static void set_true_destroy(frame_cb* p) noexcept
    {
        *static_cast<bool*>(static_cast<test_cb_node*>(p)->data) = true;
    }

    static void set_42_resume(frame_cb* p)
    {
        *static_cast<int*>(static_cast<test_cb_node*>(p)->data) = 42;
    }
};

template<auto Resume, auto Destroy>
concept has_frame_cb_target = requires {
    typename frame_cb_target<Resume, Destroy>;
};

static_assert(has_frame_cb_target<
    &test_cb_node::set_true_resume, &test_cb_node::noop>);
static_assert(has_frame_cb_target<
    &test_cb_node::noop, &test_cb_node::set_true_destroy>);
static_assert(!has_frame_cb_target<
    static_cast<void (*)(frame_cb*)>(nullptr), &test_cb_node::noop>);
static_assert(!has_frame_cb_target<
    &test_cb_node::set_true_resume,
    static_cast<void (*)(frame_cb*) noexcept>(nullptr)>);
static_assert(!has_frame_cb_target<
    &test_cb_node::set_true_resume, &test_cb_node::set_true_resume>);

struct constinit_op final : private frame_cb
{
public:
    int resumed = 0;
    int destroyed = 0;

    static void on_resume(frame_cb* p) noexcept
    {
        ++static_cast<constinit_op*>(p)->resumed;
    }

    static void on_destroy(frame_cb* p) noexcept
    {
        ++static_cast<constinit_op*>(p)->destroyed;
    }

    constexpr constinit_op() noexcept
        : frame_cb(frame_cb_target<&on_resume, &on_destroy>{})
    {
    }

    ~constinit_op() = default;

    std::coroutine_handle<> get_handle() noexcept
    {
        return this->handle();
    }
};

static_assert(std::is_trivially_destructible_v<constinit_op>);

constinit constinit_op g_constinit_op;

struct throwing_op final : frame_cb
{
    int resumed = 0;
    int destroyed = 0;
    bool should_throw = false;

    throwing_op() noexcept
        : frame_cb(frame_cb_target<&on_resume, &on_destroy>{})
    {
    }

    static void on_resume(frame_cb* p)
    {
        auto* self = static_cast<throwing_op*>(p);
        ++self->resumed;
        if(self->should_throw)
            throw std::runtime_error("resume failed");
    }

    static void on_destroy(frame_cb* p) noexcept
    {
        auto* self = static_cast<throwing_op*>(p);
        ++self->destroyed;
    }
};

struct self_deleting_op final : frame_cb
{
    int* resumed = nullptr;
    int* destroyed = nullptr;
    int* dtor_count = nullptr;

    self_deleting_op(int& r, int& d, int& dtors) noexcept
        : frame_cb(frame_cb_target<&on_resume, &on_destroy>{})
        , resumed(&r)
        , destroyed(&d)
        , dtor_count(&dtors)
    {
    }

    ~self_deleting_op()
    {
        ++*dtor_count;
    }

    static void on_resume(frame_cb* p)
    {
        auto* self = static_cast<self_deleting_op*>(p);
        ++*self->resumed;
        delete self;
    }

    static void on_destroy(frame_cb* p) noexcept
    {
        auto* self = static_cast<self_deleting_op*>(p);
        ++*self->destroyed;
        delete self;
    }
};

struct transfer_coro
{
    struct promise_type;

    struct final_awaiter
    {
        bool await_ready() const noexcept { return false; }

        std::coroutine_handle<>
        await_suspend(std::coroutine_handle<promise_type> h) noexcept
        {
            return h.promise().continuation;
        }

        void await_resume() const noexcept {}
    };

    struct promise_type
    {
        std::coroutine_handle<> continuation = std::noop_coroutine();
        int value = 0;

        transfer_coro get_return_object() noexcept
        {
            return transfer_coro{
                std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        std::suspend_always initial_suspend() noexcept { return {}; }
        final_awaiter final_suspend() noexcept { return {}; }
        void return_value(int v) noexcept { value = v; }
        void unhandled_exception() noexcept { std::terminate(); }
    };

    std::coroutine_handle<promise_type> h;

    explicit transfer_coro(std::coroutine_handle<promise_type> coro) noexcept
        : h(coro)
    {
    }

    transfer_coro(transfer_coro&& other) noexcept
        : h(std::exchange(other.h, {}))
    {
    }

    transfer_coro& operator=(transfer_coro&&) = delete;

    ~transfer_coro()
    {
        if(h)
            h.destroy();
    }
};

struct private_op final : private frame_cb
{
    transfer_coro coro_;
    int* out_ = nullptr;
    bool* destroyed_ = nullptr;

    private_op(transfer_coro&& coro, int& out, bool& destroyed) noexcept
        : frame_cb(frame_cb_target<&on_resume, &on_destroy>{})
        , coro_(std::move(coro))
        , out_(&out)
        , destroyed_(&destroyed)
    {
    }

    static void on_resume(frame_cb* p) noexcept
    {
        auto* self = static_cast<private_op*>(p);
        *self->out_ = self->coro_.h.promise().value;
    }

    static void on_destroy(frame_cb* p) noexcept
    {
        auto* self = static_cast<private_op*>(p);
        *self->destroyed_ = true;
    }

    void start() noexcept
    {
        coro_.h.promise().continuation = this->handle();
        coro_.h.resume();
    }

    std::coroutine_handle<> continuation_handle() noexcept
    {
        return this->handle();
    }
};

static_assert(!std::is_convertible_v<private_op*, frame_cb*>);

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
        test_cb_node cb(
            frame_cb_target<&test_cb_node::set_true_resume, &test_cb_node::noop>{},
            &called);

        cb.handle().resume();
        BOOST_TEST(called);
    }

    void
    testDestroyIsNoOp()
    {
        bool destroy_called = false;
        test_cb_node cb(
            frame_cb_target<&test_cb_node::noop, &test_cb_node::set_true_destroy>{},
            &destroy_called);

        cb.handle().destroy();
        BOOST_TEST(destroy_called);
    }

    void
    testDataPointerPassedThrough()
    {
        int value = 0;
        test_cb_node cb(
            frame_cb_target<&test_cb_node::set_42_resume, &test_cb_node::noop>{},
            &value);

        cb.handle().resume();
        BOOST_TEST_EQ(value, 42);
    }

    void
    testHandleDoneIsFalse()
    {
        bool called = false;
        test_cb_node cb(
            frame_cb_target<&test_cb_node::set_true_resume, &test_cb_node::noop>{},
            &called);

        BOOST_TEST(!cb.handle().done());
        BOOST_TEST_EQ(cb.handle().done(), false);
    }

    void
    testHandleInvariants()
    {
        bool called = false;
        test_cb_node cb(
            frame_cb_target<&test_cb_node::set_true_resume, &test_cb_node::noop>{},
            &called);

        auto h1 = cb.handle();
        auto h2 = cb.handle();
        BOOST_TEST(static_cast<bool>(h1));
        BOOST_TEST(h1.address() != nullptr);
        BOOST_TEST(h1 == h2);
        BOOST_TEST(h1.address() == h2.address());
        BOOST_TEST(std::coroutine_handle<>::from_address(h1.address()) == h1);
        BOOST_TEST(h1 != std::noop_coroutine());
        BOOST_TEST(!h1.done());

        bool called2 = false;
        test_cb_node cb2(
            frame_cb_target<&test_cb_node::set_true_resume, &test_cb_node::noop>{},
            &called2);
        BOOST_TEST(cb.handle() != cb2.handle());
        BOOST_TEST(cb.handle().address() != cb2.handle().address());
    }

    void
    testSequentialAndThrowingResume()
    {
        throwing_op op;
        auto h = op.handle();

        op.should_throw = true;
        bool threw = false;
        try
        {
            h.resume();
        }
        catch(std::runtime_error const&)
        {
            threw = true;
        }
        BOOST_TEST(threw);
        BOOST_TEST_EQ(op.resumed, 1);
        BOOST_TEST_EQ(op.destroyed, 0);

        op.should_throw = false;
        h.resume();
        BOOST_TEST_EQ(op.resumed, 2);
        BOOST_TEST_EQ(op.destroyed, 0);

        h.destroy();
        BOOST_TEST_EQ(op.resumed, 2);
        BOOST_TEST_EQ(op.destroyed, 1);
    }

    void
    testConstinitOp()
    {
        g_constinit_op.resumed = 0;
        g_constinit_op.destroyed = 0;

        auto h = g_constinit_op.get_handle();
        BOOST_TEST(static_cast<bool>(h));
        BOOST_TEST(!h.done());

        h.resume();
        BOOST_TEST_EQ(g_constinit_op.resumed, 1);
        BOOST_TEST_EQ(g_constinit_op.destroyed, 0);

        h.destroy();
        BOOST_TEST_EQ(g_constinit_op.resumed, 1);
        BOOST_TEST_EQ(g_constinit_op.destroyed, 1);
    }

    void
    testSelfDestruction()
    {
        {
            int resumed = 0;
            int destroyed = 0;
            int dtors = 0;
            auto* op = new self_deleting_op(resumed, destroyed, dtors);
            op->handle().resume();
            BOOST_TEST_EQ(resumed, 1);
            BOOST_TEST_EQ(destroyed, 0);
            BOOST_TEST_EQ(dtors, 1);
        }

        {
            int resumed = 0;
            int destroyed = 0;
            int dtors = 0;
            auto* op = new self_deleting_op(resumed, destroyed, dtors);
            op->handle().destroy();
            BOOST_TEST_EQ(resumed, 0);
            BOOST_TEST_EQ(destroyed, 1);
            BOOST_TEST_EQ(dtors, 1);
        }
    }

    void
    testPrivateInheritanceAndSymmetricTransfer()
    {
        auto make_coro = [](int v) -> transfer_coro
        {
            co_return v;
        };

        {
            int out = 0;
            bool destroyed = false;
            private_op op(make_coro(123), out, destroyed);
            op.start();
            BOOST_TEST_EQ(out, 123);
            BOOST_TEST(!destroyed);
        }

        {
            int out = 0;
            bool destroyed = false;
            private_op op(make_coro(456), out, destroyed);
            op.continuation_handle().destroy();
            BOOST_TEST_EQ(out, 0);
            BOOST_TEST(destroyed);
        }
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
        testHandleDoneIsFalse();
        testHandleInvariants();
        testSequentialAndThrowingResume();
        testConstinitOp();
        testSelfDestruction();
        testPrivateInheritanceAndSymmetricTransfer();
        testRootWorkBaseResumeAndAbandon();
        testWithContextAwaitable();
        testWithAsyncAwaitable();
    }
};

TEST_SUITE(frame_cb_test, "capy.frame_cb");

} // capy
} // boost
