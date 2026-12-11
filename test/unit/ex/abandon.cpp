//
// Copyright (c) 2026 Steve Gerbino
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/ex/root_promise_base.hpp>

#include <boost/capy/detail/await_suspend_helper.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/ex/context_awaitable_promise_base.hpp>
#include <boost/capy/ex/frame_allocator.hpp>
#include <boost/capy/ex/run.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/this_coro.hpp>
#include <boost/capy/ex/thread_pool.hpp>
#include <boost/capy/task.hpp>

#include <chrono>
#include <coroutine>
#include <cstddef>
#include <cstring>
#include <exception>
#include <memory>
#include <memory_resource>
#include <new>
#include <optional>
#include <queue>
#include <semaphore>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "test_helpers.hpp"

namespace boost {
namespace capy {

namespace {

// Parks the awaiting coroutine without the environment protocol,
// taking the environment from its promise instead.
struct plain_park
{
    parked* slot;

    bool await_ready() const noexcept { return false; }

    template<class Promise>
    void await_suspend(std::coroutine_handle<Promise> h) noexcept
    {
        slot->chain_ = h.promise().environment()->park(h);
        slot->raw_h_ = h;
    }

    void await_resume() const noexcept {}
};

/** A coroutine type whose promise deallocates its frame itself.

    Its allocation goes through the frame allocator in scope, like
    `frame_alloc_mixin`, but its `operator delete` calls nothing else.
*/
struct own_delete_task
{
    struct promise_type
        : context_awaitable_promise_base<promise_type>
    {
        static void* operator new(std::size_t size)
        {
            auto* mr = get_current_frame_allocator();
            if(!mr)
                mr = std::pmr::get_default_resource();
            auto total = size + sizeof(std::pmr::memory_resource*);
            void* raw = mr->allocate(total, detail::frame_alignment);
            std::memcpy(
                static_cast<char*>(raw) + size, &mr,
                sizeof(std::pmr::memory_resource*));
            return raw;
        }

        static void operator delete(void* p, std::size_t size) noexcept
        {
            std::pmr::memory_resource* mr;
            std::memcpy(
                &mr, static_cast<char*>(p) + size,
                sizeof(std::pmr::memory_resource*));
            mr->deallocate(
                p, size + sizeof(std::pmr::memory_resource*),
                detail::frame_alignment);
        }

        own_delete_task get_return_object()
        {
            return own_delete_task{
                std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        std::suspend_always initial_suspend() noexcept { return {}; }

        auto final_suspend() noexcept
        {
            struct awaiter
            {
                promise_type* p_;
                bool await_ready() const noexcept { return false; }
                std::coroutine_handle<> await_suspend(
                    std::coroutine_handle<>) const noexcept
                {
                    return p_->continuation();
                }
                void await_resume() const noexcept {}
            };
            return awaiter{this};
        }

        void return_void() noexcept {}
        void unhandled_exception() noexcept { std::terminate(); }
    };

    std::coroutine_handle<promise_type> h_;

    explicit own_delete_task(std::coroutine_handle<promise_type> h)
        : h_(h)
    {
    }

    own_delete_task(own_delete_task&& o) noexcept
        : h_(std::exchange(o.h_, nullptr))
    {
    }

    ~own_delete_task()
    {
        if(h_)
        {
            auto const* env = h_.promise().environment();
            if(lent_ && !h_.done() && !(env && env->is_unwinding()))
                std::terminate();
            h_.destroy();
        }
    }

    bool await_ready() const noexcept { return false; }

    std::coroutine_handle<> await_suspend(
        std::coroutine_handle<> cont, await_context const* env)
    {
        h_.promise().set_continuation(cont);
        h_.promise().set_environment(env);
        lent_ = true;
        return h_;
    }

    void await_resume() noexcept
    {
        lent_ = false;
    }

private:
    bool lent_ = false;
};

// Destroys a parked coroutine of another chain when the frame that
// owns it as a by-value parameter is destroyed.
struct holder_param
{
    parked* h;

    explicit holder_param(parked& slot) noexcept
        : h(&slot)
    {
    }

    holder_param(holder_param&& o) noexcept
        : h(std::exchange(o.h, nullptr))
    {
    }

    ~holder_param()
    {
        if(h && *h)
            h->reset();
    }
};

/** Parks any number of coroutines; destroying it destroys them all.

    Plays a holder whose teardown runs inside an outer one.
*/
struct parking_lot
{
    std::vector<coro_chain> hs;

    struct awaiter
    {
        parking_lot* lot;

        bool await_ready() const noexcept { return false; }

        std::coroutine_handle<>
        await_suspend(std::coroutine_handle<> h, await_context const* env)
        {
            lot->hs.push_back(env->park(h));
            return std::noop_coroutine();
        }

        void await_resume() const noexcept {}
    };

    awaiter park() noexcept { return awaiter{this}; }
};

// Records the thread that destroys the frame holding it.
struct thread_mark
{
    std::thread::id* where;

    explicit thread_mark(std::thread::id& w) noexcept
        : where(&w)
    {
    }

    thread_mark(thread_mark&& o) noexcept
        : where(std::exchange(o.where, nullptr))
    {
    }

    ~thread_mark()
    {
        if(where)
            *where = std::this_thread::get_id();
    }
};

// Parks the awaiting coroutine and signals that it did.
struct signal_park
{
    parked* slot;
    std::binary_semaphore* done;

    bool await_ready() const noexcept { return false; }

    std::coroutine_handle<>
    await_suspend(std::coroutine_handle<> h, await_context const* env) noexcept
    {
        slot->chain_ = env->park(h);
        slot->raw_h_ = h;
        done->release();
        return std::noop_coroutine();
    }

    void await_resume() const noexcept {}
};

// Counts posts and runs nothing.
struct counting_executor
{
    int* posts;

    bool operator==(counting_executor const& o) const noexcept
    {
        return posts == o.posts;
    }
    test_io_context& context() const noexcept
    {
        return default_test_io_context();
    }
    void on_work_started() const noexcept {}
    void on_work_finished() const noexcept {}
    std::coroutine_handle<> dispatch(coro_chain&& c) const
    {
        post(std::move(c));
        return std::noop_coroutine();
    }
    void post(work_item&& w) const
    {
        std::ignore = w.release();
        ++*posts;
    }
};

// A root coroutine that owns its segment, as a server's per-connection
// launcher does. The base hands env_ to each awaited operation.
struct owner_root
{
    struct promise_type
        : root_promise_base<promise_type>
    {
        template<class... Args>
        promise_type(executor_ref ex, Args&&...)
        {
            this->bind_chain(
                std::coroutine_handle<promise_type>::from_promise(*this),
                ex, {}, get_current_frame_allocator());
        }

        owner_root get_return_object()
        {
            auto self =
                std::coroutine_handle<promise_type>::from_promise(*this);
            return {self};
        }
        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_never final_suspend() noexcept { return {}; }
        void return_void() noexcept {}
        void unhandled_exception() noexcept { std::terminate(); }
    };

    std::coroutine_handle<promise_type> h;

    owner_root(std::coroutine_handle<promise_type> h_) noexcept : h(h_) {}
    owner_root(owner_root const&) = delete;

    // Once started, the frame frees itself when it finishes, or is
    // destroyed by its executor when the segment is abandoned.
    void start()
    {
        std::exchange(h, nullptr).resume();
    }

    // Only a root that never started is still ours to destroy.
    ~owner_root()
    {
        if(h)
            h.destroy();
    }
};

task<int> parked_child(parked* slot)
{
    co_await park_awaitable{slot};
    co_return 42;
}

owner_root wait_owned(
    executor_ref,
    parked* slot,
    std::optional<int>* out,
    int* unwound,
    destroy_count_t)
{
    auto t = parked_child(slot);
    auto r = co_await std::move(t);
    if(!r)
    {
        ++*unwound;
        co_return;
    }
    *out = *r;
}

} // namespace

struct abandon_test
{
    // A holder owned by a frame that the teardown destroys: every
    // parked coroutine's parent is collected, with no limit on how many.
    void testCascadeDestroysThousandWaiters()
    {
        constexpr int count = 1000;
        int inner_down = 0, outer_down = 0, server_down = 0;
        parked slot;
        std::queue<work_item> q;
        queuing_executor ex(q);
        auto inner = [](parking_lot& l, destroy_count_t) -> task<void>
        {
            co_await l.park();
        };
        auto outer = [&](parking_lot& l, destroy_count_t) -> task<void>
        {
            co_await inner(l, destroy_count_t(inner_down));
        };
        auto leaf = [](parked* s) -> task<void>
        {
            co_await park_awaitable{s};
        };
        auto server = [&](destroy_count_t) -> task<void>
        {
            parking_lot lot;
            for(int i = 0; i < count; ++i)
                run_async(ex)(outer(lot, destroy_count_t(outer_down)));
            co_await leaf(&slot);
        };
        run_async(ex)(server(destroy_count_t(server_down)));
        pump(q);
        BOOST_TEST(slot);
        BOOST_TEST_EQ(inner_down, 0);

        slot.reset();
        pump(q);
        BOOST_TEST_EQ(inner_down, count);
        BOOST_TEST_EQ(outer_down, count);
        BOOST_TEST_EQ(server_down, 1);
    }

    // A teardown started from a thread_local destructor, as its thread
    // exits, destroys the chain and frees every frame.
    void testDestroyFromThreadLocalDestructor()
    {
        alloc_counts st;
        int child_down = 0, parent_down = 0;
        parked slot;
        {
            auto child = [](parked* s, destroy_count_t)
                -> task<void>
            {
                co_await park_awaitable{s};
            };
            auto parent = [&](destroy_count_t) -> task<void>
            {
                co_await child(&slot, destroy_count_t(child_down));
            };
            int n = 0;
            test_executor ex(n);
            run_async(ex, counting_allocator<std::byte>(st))(
                parent(destroy_count_t(parent_down)));
            BOOST_TEST(slot);
            std::thread([&slot] {
                struct exit_holder
                {
                    parked* h;
                    ~exit_holder() { h->reset(); }
                };
                thread_local exit_holder holder{&slot};
            }).join();
        }
        BOOST_TEST_EQ(child_down, 1);
        BOOST_TEST_EQ(parent_down, 1);
        BOOST_TEST(st.balanced());
    }

    // A thread_local holder made before its thread first allocates a
    // frame outlives that thread's frame cache; the frames its teardown
    // frees at exit are released, not cached where nothing frees them.
    // A leak here shows only under LeakSanitizer.
    void testDestroyAtThreadExitAfterCacheDrained()
    {
        int child_down = 0, parent_down = 0;
        std::thread([&] {
            struct exit_holder
            {
                parked h;
                ~exit_holder()
                {
                    if(h)
                        h.reset();
                }
            };
            thread_local exit_holder holder;
            auto child = [](parked* s, destroy_count_t)
                -> task<void>
            {
                co_await park_awaitable{s};
            };
            auto parent = [&](destroy_count_t) -> task<void>
            {
                co_await child(&holder.h, destroy_count_t(child_down));
            };
            int n = 0;
            test_executor ex(n);
            run_async(ex)(parent(destroy_count_t(parent_down)));
            BOOST_TEST(holder.h);
        }).join();
        BOOST_TEST_EQ(child_down, 1);
        BOOST_TEST_EQ(parent_down, 1);
    }

    // A teardown started while an exception unwinds the stack destroys
    // the chain as usual.
    void testDestroyDuringUnwinding()
    {
        int child_down = 0, parent_down = 0;
        parked slot;
        auto child = [](parked* s, destroy_count_t)
            -> task<void>
        {
            co_await park_awaitable{s};
        };
        auto parent = [&](destroy_count_t) -> task<void>
        {
            co_await child(&slot, destroy_count_t(child_down));
        };
        int n = 0;
        test_executor ex(n);
        run_async(ex)(parent(destroy_count_t(parent_down)));
        BOOST_TEST(slot);

        struct unwind_holder
        {
            parked* h;
            ~unwind_holder() { h->reset(); }
        };
        try
        {
            unwind_holder holder{&slot};
            throw std::runtime_error("unwind");
        }
        catch(std::runtime_error const&)
        {
        }
        BOOST_TEST_EQ(child_down, 1);
        BOOST_TEST_EQ(parent_down, 1);
    }

    // A promise that frees its own frame through the allocator held by
    // the run_async trampoline needs nothing from capy: the trampoline
    // is destroyed only after that frame is freed.
    void testOwnOperatorDeleteNeedsNoHook()
    {
        alloc_counts st;
        int child_down = 0, parent_down = 0;
        parked slot;
        {
            auto child = [](parked* s, destroy_count_t) -> own_delete_task
            {
                co_await plain_park{s};
            };
            auto parent = [&](parked* s, destroy_count_t)
                -> task<void>
            {
                co_await child(s, destroy_count_t(child_down));
            };
            int n = 0;
            test_executor ex(n);
            run_async(ex, counting_allocator<std::byte>(st))(
                parent(&slot, destroy_count_t(parent_down)));
            BOOST_TEST(slot);

            slot.reset();
        }
        BOOST_TEST_EQ(child_down, 1);
        BOOST_TEST_EQ(parent_down, 1);
        BOOST_TEST(st.allocs > 0);
        BOOST_TEST(st.balanced());
    }

    // A teardown started while a frame is between its promise and its
    // deallocation leaves that frame's parent alone: the parent's chain
    // owns the allocator the frame is about to be freed through.
    void testNestedDestroyKeepsOuterParent()
    {
        alloc_counts st;
        int parent_down = 0, other_down = 0, other_parent_down = 0;
        parked slot, other;
        auto other_leaf = [](parked* s, destroy_count_t)
            -> task<void>
        {
            co_await park_awaitable{s};
        };
        auto other_parent = [&](destroy_count_t) -> task<void>
        {
            co_await other_leaf(&other, destroy_count_t(other_down));
        };
        auto leaf = [](holder_param, parked* s)
            -> task<void>
        {
            co_await park_awaitable{s};
        };
        auto parent = [&](destroy_count_t) -> task<void>
        {
            co_await leaf(holder_param(other), &slot);
        };
        int n = 0;
        test_executor ex(n);
        run_async(ex)(other_parent(destroy_count_t(other_parent_down)));
        run_async(ex, counting_allocator<std::byte>(st))(
            parent(destroy_count_t(parent_down)));
        BOOST_TEST(slot);
        BOOST_TEST(other);

        slot.reset();
        BOOST_TEST_EQ(other_down, 1);
        BOOST_TEST_EQ(other_parent_down, 1);
        BOOST_TEST_EQ(parent_down, 1);
        BOOST_TEST(st.allocs > 0);
        BOOST_TEST(st.balanced());
    }

    // A chain is unwound on its owner's executor, not on the thread of
    // the holder that gives it up.
    void testUnwindRunsOnOwnersExecutor()
    {
        std::thread::id child_at, root_at;
        std::thread::id pool_thread;
        parked slot;
        std::binary_semaphore done{0};
        thread_pool pool(1);
        auto child = [&](thread_mark) -> task<void>
        {
            co_await signal_park{&slot, &done};
        };
        auto root = [&](thread_mark) -> task<void>
        {
            pool_thread = std::this_thread::get_id();
            co_await child(thread_mark(child_at));
        };
        run_async(pool.get_executor())(root(thread_mark(root_at)));
        // Bounds a hang, not a timing assertion.
        if(!BOOST_TEST(done.try_acquire_for(std::chrono::seconds(30))))
            return;

        slot.reset();
        pool.join();
        BOOST_TEST(child_at == pool_thread);
        BOOST_TEST(root_at == pool_thread);
        BOOST_TEST(pool_thread != std::this_thread::get_id());
    }

    // Across run on another executor, the inner segment is unwound on
    // that executor and the parent then on the caller's.
    void testUnwindAcrossRunBoundary()
    {
        std::thread::id child_at, parent_at;
        std::thread::id inner_thread, caller_thread;
        parked slot;
        std::binary_semaphore done{0};
        thread_pool caller(1);
        thread_pool inner(1);
        auto child = [&](thread_mark) -> task<void>
        {
            inner_thread = std::this_thread::get_id();
            co_await signal_park{&slot, &done};
        };
        auto parent = [&](thread_mark) -> task<void>
        {
            caller_thread = std::this_thread::get_id();
            co_await capy::run(inner.get_executor())(
                child(thread_mark(child_at)));
        };
        run_async(caller.get_executor())(parent(thread_mark(parent_at)));
        // Bounds a hang, not a timing assertion.
        if(!BOOST_TEST(done.try_acquire_for(std::chrono::seconds(30))))
            return;

        slot.reset();
        // The launch holds work on the caller until its unwind is done,
        // which follows the inner one.
        caller.join();
        inner.join();
        BOOST_TEST(child_at == inner_thread);
        BOOST_TEST(parent_at == caller_thread);
        BOOST_TEST(inner_thread != caller_thread);
    }

    // A segment is posted for unwind once; discarding the posted
    // unwind chain destroys the root frame in place without re-posting.
    void testSecondAbandonDoesNothing()
    {
        int posts = 0;
        int down = 0;
        auto probe = [](destroy_count_t) -> task<void> { co_return; };
        auto t = probe(destroy_count_t(down));
        counting_executor ex{&posts};
        chain_state owner;
        owner.bind(t.handle(), ex);
        owner.arm_root();
        t.release();
        coro_chain::from_address(&owner).reset();
        BOOST_TEST(owner.abandoned());
        BOOST_TEST_EQ(posts, 1);
        BOOST_TEST_EQ(down, 0);
        // Discarding the posted unwind chain destroys root_ in place without re-posting.
        coro_chain::from_address(&owner).reset();
        BOOST_TEST_EQ(posts, 1);
        BOOST_TEST_EQ(down, 1);
    }

    // A standalone root chain_state with no executor is destroyed directly.
    void testAbandonWithoutOwnerDestroys()
    {
        int down = 0;
        auto probe = [](destroy_count_t) -> task<void> { co_return; };
        auto t = probe(destroy_count_t(down));
        chain_state st;
        st.bind_root(t.handle());
        st.arm_root();
        t.release();
        auto c = coro_chain::from_address(&st);
        c.reset();
        BOOST_TEST(st.abandoned());
        BOOST_TEST_EQ(down, 1);
    }

    // An owner reads its segment's result once the segment completes.
    void testAbandonableSeesCompletion()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        parked slot;
        std::optional<int> out;
        int unwound = 0;
        int freed = 0;

        auto root = wait_owned(
            ex, &slot, &out, &unwound, destroy_count_t(freed));
        root.start();
        if(!BOOST_TEST(slot))
            return;

        slot.resume();
        BOOST_TEST_EQ(freed, 1);
        BOOST_TEST(out == 42);
        BOOST_TEST_EQ(unwound, 0);
        BOOST_TEST(q.empty());
    }

    // Abandoning the parked child resumes the owner with no result.
    void testAbandonableSeesAbandon()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        parked slot;
        std::optional<int> out;
        int unwound = 0;
        int freed = 0;

        auto root = wait_owned(
            ex, &slot, &out, &unwound, destroy_count_t(freed));
        root.start();
        if(!BOOST_TEST(slot))
            return;

        slot.reset();
        if(!BOOST_TEST_EQ(q.size(), 1u))
            return;
        auto c = std::move(q.front());
        q.pop();
        c.resume();

        BOOST_TEST_EQ(freed, 1);
        BOOST_TEST(!out);
        BOOST_TEST_EQ(unwound, 1);
    }

    // A non-coroutine root_work_base bridge calling safe_resume preserves
    // the caller thread's TLS frame allocator across start() and resume().
    void testRootWorkBaseSafeResumePreservesTls()
    {
        struct bridge_op final : root_work_base<bridge_op>
        {
            std::optional<task<int>> aw_;
            std::pmr::memory_resource* alloc_ = nullptr;
            std::optional<int> result_;
            bool abandoned_ = false;

            bridge_op(task<int> t, std::pmr::memory_resource* alloc) noexcept
                : aw_(std::move(t))
                , alloc_(alloc)
            {
            }

            void start(executor_ref ex)
            {
                auto h = this->bind_chain(ex, {}, alloc_);
                if(aw_->await_ready())
                {
                    on_resume();
                    return;
                }
                auto next = detail::call_await_suspend(&*aw_, h, &this->env_);
                if(next != std::noop_coroutine())
                    safe_resume(next);
            }

            void on_resume()
            {
                result_ = aw_->await_resume();
                aw_.reset();
            }

            void on_abandon() noexcept
            {
                aw_.reset();
                abandoned_ = true;
            }
        };

        std::pmr::monotonic_buffer_resource outer_mr;
        std::pmr::monotonic_buffer_resource inner_mr;
        std::queue<work_item> q;
        queuing_executor ex(q);

        auto child = [](
            parked* s,
            std::pmr::memory_resource*& seen) -> task<int>
        {
            seen = co_await this_coro::frame_allocator;
            co_await park_awaitable{s};
            co_return 42;
        };

        set_current_frame_allocator(&outer_mr);
        {
            parked slot;
            std::pmr::memory_resource* seen = nullptr;
            bridge_op op(child(&slot, seen), &inner_mr);
            op.start(ex);
            BOOST_TEST(get_current_frame_allocator() == &outer_mr);
            BOOST_TEST(seen == &inner_mr);
            BOOST_TEST(slot);

            slot.resume();
            BOOST_TEST(op.result_ == 42);
            BOOST_TEST(!op.abandoned_);
            BOOST_TEST(get_current_frame_allocator() == &outer_mr);
        }
        {
            parked slot;
            std::pmr::memory_resource* seen = nullptr;
            bridge_op op(child(&slot, seen), &inner_mr);
            op.start(ex);
            BOOST_TEST(get_current_frame_allocator() == &outer_mr);
            BOOST_TEST(slot);

            slot.reset();
            pump(q);
            BOOST_TEST(!op.result_);
            BOOST_TEST(op.abandoned_);
            BOOST_TEST(get_current_frame_allocator() == &outer_mr);
        }
        set_current_frame_allocator(nullptr);
    }

    void
    run()
    {
        testCascadeDestroysThousandWaiters();
        testDestroyFromThreadLocalDestructor();
        testDestroyDuringUnwinding();
        testDestroyAtThreadExitAfterCacheDrained();
        testOwnOperatorDeleteNeedsNoHook();
        testNestedDestroyKeepsOuterParent();
        testUnwindRunsOnOwnersExecutor();
        testUnwindAcrossRunBoundary();
        testSecondAbandonDoesNothing();
        testAbandonWithoutOwnerDestroys();
        testAbandonableSeesCompletion();
        testAbandonableSeesAbandon();
        testRootWorkBaseSafeResumePreservesTls();
    }
};

TEST_SUITE(
    abandon_test,
    "boost.capy.ex.abandon");

} // capy
} // boost
