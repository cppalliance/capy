//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header files are self-contained.
#include <boost/capy/ex/work.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/ex/root_promise_base.hpp>

#include <boost/capy/ex/any_executor.hpp>
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/executor_ref.hpp>
#include <boost/capy/ex/frame_allocator.hpp>
#include <boost/capy/ex/strand.hpp>
#include <boost/capy/ex/thread_pool.hpp>

#include <atomic>
#include <coroutine>
#include <latch>
#include <memory_resource>
#include <queue>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

#include "death_test.hpp"
#include "test_helpers.hpp"

namespace boost {
namespace capy {

namespace {

static_assert(std::is_standard_layout_v<work_node>);
static_assert(sizeof(work_node) == 3 * sizeof(void*));
static_assert(sizeof(coro_chain) == sizeof(void*));
static_assert(sizeof(work_item) == sizeof(void*));
static_assert(sizeof(work_queue) == 2 * sizeof(void*));
static_assert(std::is_base_of_v<work_item, coro_chain>);
static_assert(std::is_base_of_v<work_node, chain_state>);
static_assert(!std::is_copy_constructible_v<coro_chain>);
static_assert(!std::is_copy_assignable_v<coro_chain>);
static_assert(std::is_nothrow_move_constructible_v<coro_chain>);
static_assert(std::is_nothrow_move_assignable_v<coro_chain>);
static_assert(!std::is_copy_constructible_v<work_item>);
static_assert(!std::is_copy_assignable_v<work_item>);
static_assert(std::is_nothrow_move_constructible_v<work_item>);
static_assert(std::is_nothrow_move_assignable_v<work_item>);

struct step_coro
{
    struct promise_type
    {
        int* resumed = nullptr;
        int* destroyed = nullptr;
        std::pmr::memory_resource** seen_alloc = nullptr;

        promise_type(
            int& r,
            int& d,
            std::pmr::memory_resource** a = nullptr) noexcept
            : resumed(&r)
            , destroyed(&d)
            , seen_alloc(a)
        {
        }

        ~promise_type()
        {
            if(destroyed)
                ++*destroyed;
        }

        step_coro get_return_object() noexcept
        {
            return {std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_always final_suspend() noexcept { return {}; }
        void return_void() noexcept {}
        void unhandled_exception() noexcept { std::terminate(); }
    };

    std::coroutine_handle<promise_type> h;
};

step_coro make_step(
    int& resumed,
    int& destroyed,
    std::pmr::memory_resource** seen_alloc = nullptr)
{
    (void)destroyed;
    if(seen_alloc)
        *seen_alloc = get_current_frame_allocator();
    ++resumed;
    co_return;
}

struct custom_op : work_node
{
    std::vector<int>* order = nullptr;
    int* destroyed = nullptr;
    int id = 0;

    custom_op(std::vector<int>& ord, int& d, int i) noexcept
        : work_node{&do_resume, &do_destroy, nullptr}
        , order(&ord)
        , destroyed(&d)
        , id(i)
    {
    }

    static void do_resume(work_node* p)
    {
        auto* self = static_cast<custom_op*>(p);
        self->order->push_back(self->id);
    }

    static void do_destroy(work_node* p) noexcept
    {
        auto* self = static_cast<custom_op*>(p);
        ++*self->destroyed;
    }
};

struct atomic_work_op : work_node
{
    std::atomic<int>* ran = nullptr;
    std::atomic<int>* destroyed = nullptr;
    std::latch* done = nullptr;

    atomic_work_op(
        std::atomic<int>& r,
        std::atomic<int>& d,
        std::latch* l = nullptr) noexcept
        : work_node{&do_resume, &do_destroy, nullptr}
        , ran(&r)
        , destroyed(&d)
        , done(l)
    {
    }

    static void do_resume(work_node* p)
    {
        auto* self = static_cast<atomic_work_op*>(p);
        self->ran->fetch_add(1, std::memory_order_relaxed);
        if(self->done)
            self->done->count_down();
    }

    static void do_destroy(work_node* p) noexcept
    {
        auto* self = static_cast<atomic_work_op*>(p);
        self->destroyed->fetch_add(1, std::memory_order_relaxed);
    }
};

struct blocking_work_op : work_node
{
    std::latch* started = nullptr;
    std::latch* release = nullptr;

    blocking_work_op(std::latch& s, std::latch& r) noexcept
        : work_node{&do_resume, &do_destroy, nullptr}
        , started(&s)
        , release(&r)
    {
    }

    static void do_resume(work_node* p)
    {
        auto* self = static_cast<blocking_work_op*>(p);
        self->started->count_down();
        self->release->wait();
    }

    static void do_destroy(work_node*) noexcept
    {
    }
};

} // namespace

struct coro_chain_test
{
    void testEmptyAndMove()
    {
        int r = 0, d = 0;
        auto sc = make_step(r, d);
        chain_state st;
        st.bind_root(sc.h);
        st.arm_root();

        coro_chain empty;
        BOOST_TEST(!empty);
        BOOST_TEST(!empty.release_handle());
        BOOST_TEST(empty.release_address() == nullptr);

        coro_chain c1 = coro_chain::from_address(&st);
        BOOST_TEST(static_cast<bool>(c1));

        coro_chain c2(std::move(c1));
        BOOST_TEST(!c1);
        BOOST_TEST(static_cast<bool>(c2));

        c1 = std::move(c2);
        BOOST_TEST(static_cast<bool>(c1));
        BOOST_TEST(!c2);

        // Destroying c1 at scope exit unwinds sc.h
        c1.reset();
        BOOST_TEST(!c1);
        BOOST_TEST_EQ(r, 0);
        BOOST_TEST_EQ(d, 1);
    }

    void testResumeAndFrameAllocator()
    {
        int r = 0, d = 0;
        std::pmr::memory_resource* seen = nullptr;
        std::pmr::monotonic_buffer_resource mr;

        auto sc = make_step(r, d, &seen);
        chain_state st;
        st.bind_root(sc.h);
        st.set_leaf(sc.h, &mr);

        auto* outer_before = get_current_frame_allocator();
        coro_chain c = coro_chain::from_address(&st);
        c();
        BOOST_TEST(!c);
        BOOST_TEST_EQ(r, 1);
        BOOST_TEST_EQ(d, 0);
        BOOST_TEST(seen == &mr);
        BOOST_TEST(get_current_frame_allocator() == outer_before);

        sc.h.destroy();
        BOOST_TEST_EQ(d, 1);
    }

    void testReleaseHandleAndAddress()
    {
        int r = 0, d = 0;
        auto sc = make_step(r, d);
        chain_state st;
        st.bind_root(sc.h);
        st.arm_root();

        coro_chain c = coro_chain::from_address(&st);
        void* addr = c.release_address();
        BOOST_TEST(!c);
        BOOST_TEST(addr == &st);
        BOOST_TEST_EQ(d, 0);

        coro_chain c2 = coro_chain::from_address(addr);
        auto h = c2.release_handle();
        BOOST_TEST(!c2);
        BOOST_TEST(h == sc.h);
        BOOST_TEST_EQ(d, 0);

        h.destroy();
        BOOST_TEST_EQ(d, 1);
    }

    void testQueueFifoSpliceAndRaiiClear()
    {
        int r1 = 0, d1 = 0, r2 = 0, d2 = 0, r3 = 0, d3 = 0;
        auto sc1 = make_step(r1, d1);
        auto sc2 = make_step(r2, d2);
        auto sc3 = make_step(r3, d3);

        chain_state st1, st2, st3;
        st1.bind_root(sc1.h);
        st1.arm_root();
        st2.bind_root(sc2.h);
        st2.arm_root();
        st3.bind_root(sc3.h);
        st3.arm_root();

        {
            work_queue q1;
            BOOST_TEST(q1.empty());
            q1.push(coro_chain::from_address(&st1));
            BOOST_TEST(!q1.empty());

            work_queue q2;
            q2.push(coro_chain::from_address(&st2));
            q2.push(coro_chain::from_address(&st3));

            q1.splice(std::move(q2));
            BOOST_TEST(q2.empty());

            auto first = q1.pop();
            BOOST_TEST(static_cast<bool>(first));
            first.resume();
            BOOST_TEST_EQ(r1, 1);
            sc1.h.destroy();
            BOOST_TEST_EQ(d1, 1);

            // Leaving q1 non-empty at scope exit unwinds st2 and st3
            BOOST_TEST_EQ(d2, 0);
            BOOST_TEST_EQ(d3, 0);
        }

        BOOST_TEST_EQ(r2, 0);
        BOOST_TEST_EQ(r3, 0);
        BOOST_TEST_EQ(d2, 1);
        BOOST_TEST_EQ(d3, 1);
    }

    void testWorkQueueMixedFifoAndRaii()
    {
        std::vector<int> order;
        int op_destroyed = 0;
        int r1 = 0, d1 = 0, r2 = 0, d2 = 0;
        auto sc1 = make_step(r1, d1);
        auto sc2 = make_step(r2, d2);

        chain_state st1, st2;
        st1.bind_root(sc1.h);
        st1.arm_root();
        st2.bind_root(sc2.h);
        st2.arm_root();

        custom_op op1{order, op_destroyed, 10};
        custom_op op2{order, op_destroyed, 20};
        custom_op sentinel{order, op_destroyed, 99};

        {
            work_queue wq;
            BOOST_TEST(wq.empty());

            wq.push(&op1);
            wq.push(coro_chain::from_address(&st1));
            wq.push(&sentinel);
            wq.push(&op2);
            wq.push(coro_chain::from_address(&st2));

            // 1. Pop op1 and resume
            auto w1 = wq.pop();
            BOOST_TEST(w1.target() == &op1);
            w1.resume();
            BOOST_TEST_EQ(order.size(), 1u);
            BOOST_TEST_EQ(order[0], 10);

            // 2. Pop st1 (coro_chain converted to work_item) and resume
            auto w2 = wq.pop();
            BOOST_TEST(w2.target() == &st1);
            w2();
            BOOST_TEST_EQ(r1, 1);
            sc1.h.destroy();
            BOOST_TEST_EQ(d1, 1);

            // 3. Pop sentinel and disarm via release()
            auto w3 = wq.pop();
            BOOST_TEST(w3.target() == &sentinel);
            BOOST_TEST(w3.release() == &sentinel);
            BOOST_TEST(!w3);

            // Remaining in wq: op2 and st2 -> destroyed by ~work_queue()
            BOOST_TEST_EQ(op_destroyed, 0);
            BOOST_TEST_EQ(d2, 0);
        }

        BOOST_TEST_EQ(op_destroyed, 1);
        BOOST_TEST_EQ(r2, 0);
        BOOST_TEST_EQ(d2, 1);
    }

    void testExecutionContextIsShutdown()
    {
        struct dummy_ctx : execution_context
        {
            dummy_ctx() : execution_context(this) {}
            void do_shutdown() noexcept { shutdown(); }
        };

        dummy_ctx ctx;
        BOOST_TEST(!ctx.is_shutdown());
        ctx.do_shutdown();
        BOOST_TEST(ctx.is_shutdown());
    }

    void testResumeRestoresTlsWhenSavedEqualsAlloc()
    {
        auto* alloc_a = std::pmr::new_delete_resource();
        auto* alloc_b = std::pmr::null_memory_resource();

        struct spoiler
        {
            struct promise_type
            {
                std::pmr::memory_resource* target;
                spoiler get_return_object() noexcept
                {
                    return {std::coroutine_handle<promise_type>::from_promise(*this)};
                }
                std::suspend_always initial_suspend() noexcept { return {}; }
                std::suspend_always final_suspend() noexcept { return {}; }
                void return_void() noexcept {}
                void unhandled_exception() noexcept {}
            };
            std::coroutine_handle<promise_type> h;
            ~spoiler() { if(h) h.destroy(); }
        };

        auto make_spoiler = [](std::pmr::memory_resource* target) -> spoiler
        {
            set_current_frame_allocator(target);
            co_return;
        };

        auto s = make_spoiler(alloc_b);
        chain_state st;
        st.bind_root(s.h, alloc_a);
        st.arm_root();

        set_current_frame_allocator(alloc_a);
        auto c = coro_chain::from_address(&st);
        c.resume();
        BOOST_TEST(get_current_frame_allocator() == alloc_a);
        set_current_frame_allocator(nullptr);
    }

    void testResumeRestoresTlsOnException()
    {
        auto* outer_alloc = std::pmr::null_memory_resource();
        auto* inner_alloc = std::pmr::new_delete_resource();

        struct throwing_coro
        {
            struct promise_type
            {
                throwing_coro get_return_object() noexcept
                {
                    return {std::coroutine_handle<promise_type>::from_promise(*this)};
                }
                std::suspend_always initial_suspend() noexcept { return {}; }
                std::suspend_always final_suspend() noexcept { return {}; }
                void return_void() noexcept {}
                void unhandled_exception() { throw; }
            };
            std::coroutine_handle<promise_type> h;
            ~throwing_coro() { if(h) h.destroy(); }
        };

        auto make_thrower = []() -> throwing_coro
        {
            static volatile bool always = true;
            if(always)
                throw std::runtime_error("boom");
            co_return;
        };

        auto tc = make_thrower();
        chain_state st;
        st.bind_root(tc.h, inner_alloc);
        st.arm_root();

        set_current_frame_allocator(outer_alloc);
        auto c = coro_chain::from_address(&st);
        BOOST_TEST_THROWS(c.resume(), std::runtime_error);
        BOOST_TEST(get_current_frame_allocator() == outer_alloc);
        set_current_frame_allocator(nullptr);
    }

    void testQueueMoveAssignPreservesReentrantPosts()
    {
        struct reentrant_ctx : execution_context
        {
            work_queue wq;
            reentrant_ctx() : execution_context(this) {}
            ~reentrant_ctx()
            {
                shutdown();
                wq.clear();
                destroy();
            }
        };

        struct reentrant_ex
        {
            reentrant_ctx* ctx;
            execution_context& context() const noexcept { return *ctx; }
            void on_work_started() const noexcept {}
            void on_work_finished() const noexcept {}
            bool operator==(reentrant_ex const& o) const noexcept { return ctx == o.ctx; }
            std::coroutine_handle<> dispatch(coro_chain&& c) const
            {
                post(std::move(c));
                return std::noop_coroutine();
            }
            void post(work_item&& w) const
            {
                ctx->wq.push(std::move(w));
            }
        };

        // work_queue::operator=
        {
            reentrant_ctx ctx;
            reentrant_ex ex{&ctx};
            int r = 0, d = 0;
            auto sc = make_step(r, d);
            chain_state st;
            st.bind(sc.h, ex);
            st.arm_root();
            ctx.wq.push(coro_chain::from_address(&st));

            work_queue empty_q;
            ctx.wq = std::move(empty_q);
            // Abandoning st posted the unwind chain back into ctx.wq;
            // operator= must not overwrite it with empty_q.
            BOOST_TEST(!ctx.wq.empty());
            BOOST_TEST_EQ(d, 0);
            ctx.wq.clear();
            BOOST_TEST_EQ(d, 1);
        }
    }

    void testPostCustomWorkItemToExecutors()
    {
        thread_pool pool(1);
        auto pool_ex = pool.get_executor();
        strand<thread_pool::executor_type> st_ex(pool_ex);
        executor_ref ref_ex(pool_ex);
        any_executor any_ex(pool_ex);

        std::atomic<int> ran{0};
        std::atomic<int> destroyed{0};
        std::latch done(4);

        atomic_work_op op_pool{ran, destroyed, &done};
        atomic_work_op op_strand{ran, destroyed, &done};
        atomic_work_op op_ref{ran, destroyed, &done};
        atomic_work_op op_any{ran, destroyed, &done};

        pool_ex.post(work_item{&op_pool});
        st_ex.post(work_item{&op_strand});
        ref_ex.post(work_item{&op_ref});
        any_ex.post(work_item{&op_any});

        done.wait();
        pool.join();

        BOOST_TEST_EQ(ran.load(), 4);
        BOOST_TEST_EQ(destroyed.load(), 0);
    }

    void testPostThrowingPreservesCoroChain()
    {
        struct throwing_ex
        {
            bool operator==(throwing_ex const&) const noexcept { return true; }
            test_io_context& context() const noexcept
            {
                return default_test_io_context();
            }
            void on_work_started() const noexcept {}
            void on_work_finished() const noexcept {}
            std::coroutine_handle<> dispatch(coro_chain&&) const
            {
                throw std::runtime_error("dispatch failed");
            }
            void post(work_item&&) const
            {
                throw std::runtime_error("post failed");
            }
        };

        static_assert(Executor<throwing_ex>);

        throwing_ex ex;
        executor_ref ref_ex(ex);
        any_executor any_ex(ex);

        int r = 0, d = 0;
        auto sc = make_step(r, d);
        chain_state st;
        st.bind(sc.h, ref_ex);
        st.arm_root();
        coro_chain c = coro_chain::from_address(&st);

        BOOST_TEST_THROWS(ex.post(std::move(c)), std::runtime_error);
        BOOST_TEST(static_cast<bool>(c));
        BOOST_TEST(!st.abandoned());
        BOOST_TEST_EQ(d, 0);

        BOOST_TEST_THROWS(ref_ex.post(std::move(c)), std::runtime_error);
        BOOST_TEST(static_cast<bool>(c));
        BOOST_TEST(!st.abandoned());
        BOOST_TEST_EQ(d, 0);

        BOOST_TEST_THROWS(any_ex.post(std::move(c)), std::runtime_error);
        BOOST_TEST(static_cast<bool>(c));
        BOOST_TEST(!st.abandoned());
        BOOST_TEST_EQ(d, 0);

        BOOST_TEST_THROWS(c.post(), std::runtime_error);
        BOOST_TEST(static_cast<bool>(c));
        BOOST_TEST(!st.abandoned());
        BOOST_TEST_EQ(d, 0);

        auto h = c.release_handle();
        BOOST_TEST(!c);
        BOOST_TEST(h == sc.h);
        h.destroy();
        BOOST_TEST_EQ(d, 1);

#if !defined(_WIN32)
        // A throwing post inside abandon() terminates without
        // re-entering abandon() to destroy root_ on the calling thread.
        BOOST_TEST(terminates([] {
            static int root_destroyed = 0;
            std::set_terminate([] {
                ::_exit(root_destroyed == 0 ? terminated_status : 1);
            });
            throwing_ex tex;
            int r2 = 0;
            auto sc2 = make_step(r2, root_destroyed);
            chain_state st2;
            st2.bind(sc2.h, tex);
            st2.arm_root();
            coro_chain::from_address(&st2).reset();
        }));
#endif
    }

    void testShutdownCleanupForCustomWorkItems()
    {
        // 1. thread_pool shutdown destroys queued non-coroutine work_items
        {
            std::atomic<int> ran{0};
            std::atomic<int> destroyed{0};
            std::latch started(1);
            std::latch release(1);

            blocking_work_op blocker{started, release};
            atomic_work_op op1{ran, destroyed};
            atomic_work_op op2{ran, destroyed};

            {
                thread_pool pool(1);
                auto ex = pool.get_executor();

                ex.post(work_item{&blocker});
                started.wait();

                ex.post(work_item{&op1});
                ex.post(work_item{&op2});

                pool.stop();
                release.count_down();
            }

            BOOST_TEST_EQ(ran.load(), 0);
            BOOST_TEST_EQ(destroyed.load(), 2);
        }

        // 2. strand shutdown destroys queued non-coroutine work_items
        {
            std::atomic<int> ran{0};
            std::atomic<int> destroyed{0};
            atomic_work_op op1{ran, destroyed};
            atomic_work_op op2{ran, destroyed};

            std::queue<work_item> q;
            closable_test_context ctx;
            queuing_executor qe(q);
            qe.ctx_ = &ctx;
            strand<queuing_executor> s(qe);

            s.post(work_item{&op1});
            s.post(work_item{&op2});

            ctx.shutdown();
            while(!q.empty())
            {
                q.front().reset();
                q.pop();
            }

            BOOST_TEST_EQ(ran.load(), 0);
            BOOST_TEST_EQ(destroyed.load(), 2);
        }
    }

    void run()
    {
        testEmptyAndMove();
        testResumeAndFrameAllocator();
        testResumeRestoresTlsWhenSavedEqualsAlloc();
        testResumeRestoresTlsOnException();
        testReleaseHandleAndAddress();
        testQueueFifoSpliceAndRaiiClear();
        testQueueMoveAssignPreservesReentrantPosts();
        testWorkQueueMixedFifoAndRaii();
        testExecutionContextIsShutdown();
        testPostCustomWorkItemToExecutors();
        testPostThrowingPreservesCoroChain();
        testShutdownCleanupForCustomWorkItems();
    }
};

TEST_SUITE(
    coro_chain_test,
    "boost.capy.ex.coro_chain");

} // namespace capy
} // namespace boost
