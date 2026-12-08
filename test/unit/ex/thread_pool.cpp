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
#include <boost/capy/ex/thread_pool.hpp>

#include <boost/capy/concept/execution_context.hpp>
#include <boost/capy/concept/executor.hpp>
#include <boost/capy/ex/async_event.hpp>
#include <boost/capy/ex/recycling_memory_resource.hpp>
#include <boost/capy/ex/run.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/work_guard.hpp>
#include <boost/capy/task.hpp>

#include "death_test.hpp"
#include "test_helpers.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <condition_variable>
#include <memory>
#include <semaphore>
#include <thread>
#include <vector>

namespace boost {
namespace capy {

namespace {

// Verify concepts at compile time
static_assert(Executor<thread_pool::executor_type>,
    "thread_pool::executor_type must satisfy Executor concept");
static_assert(ExecutionContext<thread_pool>,
    "thread_pool must satisfy ExecutionContext concept");

// Simple service for testing inherited functionality
struct test_service : execution_context::service
{
    int value = 0;

    explicit test_service(execution_context&) {}

    test_service(execution_context&, int v)
        : value(v)
    {
    }

    void shutdown() override {}
};

// Probe coroutine starts suspended; resuming it completes and
// auto-destroys the frame (suspend_never final). If never
// resumed, probe_coro's dtor destroys it.
struct probe_coro
{
    struct promise_type
    {
        probe_coro
        get_return_object() noexcept
        {
            return probe_coro{
                std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_never final_suspend() noexcept { return {}; }
        void return_void() noexcept {}
        void unhandled_exception() { std::terminate(); }
    };

    std::coroutine_handle<promise_type> h_;

    ~probe_coro() { if(h_) h_.destroy(); }

    probe_coro(probe_coro&& other) noexcept
        : h_(other.h_) { other.h_ = nullptr; }

    std::coroutine_handle<void> handle() const noexcept { return h_; }
    void release() noexcept { h_ = nullptr; }

private:
    explicit probe_coro(std::coroutine_handle<promise_type> h)
        : h_(h) {}
};

inline probe_coro
make_probe()
{
    co_return;
}

#if defined(BOOST_CAPY_TEST_CAN_GET_THREAD_NAME)
// Result storage for thread name check
struct name_check_result
{
    std::atomic<bool> done{false};
    std::atomic<bool> matches{false};
};

// Coroutine that checks thread name when resumed on pool thread.
// Arguments are forwarded to promise_type constructor.
struct name_checker
{
    struct promise_type
    {
        name_check_result& result;
        char const* prefix;

        promise_type(name_check_result& r, char const* p)
            : result(r), prefix(p) {}

        name_checker get_return_object()
        {
            return {std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_never final_suspend() noexcept
        {
            result.matches.store(thread_name_starts_with(prefix));
            result.done.store(true);
            return {};
        }
        void return_void() {}
        void unhandled_exception() {}
    };

    std::coroutine_handle<promise_type> h;
    operator std::coroutine_handle<>() const { return h; }
};

name_checker check_thread_name(name_check_result& result, char const* prefix)
{
    // Parameters forwarded to promise_type constructor, not used here.
    (void)result;
    (void)prefix;
    co_return;
}
#endif

// Posts during shutdown, as a primitive owned by a frame that a
// service's shutdown destroys would.
struct late_poster : execution_context::service
{
    thread_pool::executor_type ex_;
    coro_chain* c_;

    late_poster(
        execution_context&,
        thread_pool::executor_type ex,
        coro_chain& c)
        : ex_(ex)
        , c_(&c)
    {
    }

    void shutdown() override
    {
        ex_.post(std::move(*c_));
    }
};

// Posts from its destructor, after the pool's services shut down.
struct dtor_poster : execution_context::service
{
    thread_pool::executor_type ex_;
    coro_chain* c_;

    dtor_poster(
        execution_context&,
        thread_pool::executor_type ex,
        coro_chain& c)
        : ex_(ex)
        , c_(&c)
    {
    }

    ~dtor_poster()
    {
        ex_.post(std::move(*c_));
    }

    void shutdown() override {}
};

// Posts from a thread of its own while the pool's services shut down,
// and joins that thread before its shutdown() returns.
struct shutdown_poster : execution_context::service
{
    thread_pool::executor_type ex_;
    std::vector<coro_chain>* cs_;

    shutdown_poster(
        execution_context&,
        thread_pool::executor_type ex,
        std::vector<coro_chain>& cs)
        : ex_(ex)
        , cs_(&cs)
    {
    }

    void shutdown() override
    {
        std::thread t([this]
        {
            for(auto& c : *cs_)
                ex_.post(std::move(c));
        });
        t.join();
    }
};

// A second late_poster, so one can be created while the first exists.
struct later_poster : late_poster
{
    using late_poster::late_poster;
};

// Records, when the pool destroys it, how many probes were already
// destroyed. Made after the services the test creates, it is destroyed
// before them.
struct teardown_witness : execution_context::service
{
    int const* down_;
    int* seen_;

    teardown_witness(execution_context&, int const& down, int& seen)
        : down_(&down)
        , seen_(&seen)
    {
    }

    ~teardown_witness()
    {
        *seen_ = *down_;
    }

    void shutdown() override {}
};

// Creates a later_poster on the pool when destroyed.
struct poster_maker
{
    thread_pool* pool;
    coro_chain* c;

    poster_maker(thread_pool& p, coro_chain& cont) noexcept
        : pool(&p)
        , c(&cont)
    {
    }

    poster_maker(poster_maker&& o) noexcept
        : pool(std::exchange(o.pool, nullptr))
        , c(o.c)
    {
    }

    ~poster_maker()
    {
        if(pool)
            pool->make_service<later_poster>(pool->get_executor(), *c);
    }
};

#if !defined(_WIN32) && !defined(NDEBUG)
// Creates a dtor_poster on the pool when destroyed.
struct dtor_poster_maker
{
    thread_pool* pool;
    coro_chain* c;

    dtor_poster_maker(thread_pool& p, coro_chain& cont) noexcept
        : pool(&p)
        , c(&cont)
    {
    }

    dtor_poster_maker(dtor_poster_maker&& o) noexcept
        : pool(std::exchange(o.pool, nullptr))
        , c(o.c)
    {
    }

    ~dtor_poster_maker()
    {
        if(pool)
            pool->make_service<dtor_poster>(pool->get_executor(), *c);
    }
};
#endif

// Parks the awaiting coroutine in a slot and signals that it did.
struct signal_park
{
    capy::parked* slot;
    std::binary_semaphore* parked;

    bool await_ready() const noexcept { return false; }

    std::coroutine_handle<>
    await_suspend(std::coroutine_handle<> h, await_context const* env) noexcept
    {
        slot->chain_ = env->park(h);
        slot->raw_h_ = h;
        parked->release();
        return std::noop_coroutine();
    }

    void await_resume() const noexcept {}
};

} // namespace

struct thread_pool_test
{
    void
    testConstruct()
    {
        // Default construction (hardware concurrency)
        {
            thread_pool pool;
        }

        // Explicit thread count
        {
            thread_pool pool(2);
        }

        // Single thread
        {
            thread_pool pool(1);
        }
    }

    void
    testGetExecutor()
    {
        thread_pool pool(1);
        auto ex = pool.get_executor();

        // Multiple calls return equal executors
        auto ex2 = pool.get_executor();
        BOOST_TEST(ex == ex2);
    }

    void
    testContext()
    {
        thread_pool pool(1);
        auto ex = pool.get_executor();

        // context() returns reference to owning thread_pool
        BOOST_TEST_EQ(&ex.context(), &pool);
    }

    void
    testExecutorEquality()
    {
        thread_pool pool1(1);
        thread_pool pool2(1);

        auto ex1a = pool1.get_executor();
        auto ex1b = pool1.get_executor();
        auto ex2 = pool2.get_executor();

        // Same pool = equal
        BOOST_TEST(ex1a == ex1b);

        // Different pools = not equal
        BOOST_TEST(!(ex1a == ex2));
    }

    void
    testPostWork()
    {
        chain_state st;
        st.bind_root(std::noop_coroutine());
        st.arm_root();
        thread_pool pool(1);
        auto ex = pool.get_executor();

        // Post a noop coroutine and verify no exceptions
        ex.post(coro_chain::from_address(&st));

        // Basic test: pool constructs and destructs without issue
        (void)ex;
    }

    void
    testWorkCounting()
    {
        thread_pool pool(1);
        auto ex = pool.get_executor();

        // Work counting should not throw
        ex.on_work_started();
        ex.on_work_started();
        ex.on_work_finished();
        ex.on_work_finished();
    }

    void
    testDispatch()
    {
        // From outside any pool, dispatch() posts.
        auto probe = make_probe();
        auto probe_h = probe.handle();
        chain_state st;
        st.bind_root(probe_h);
        st.arm_root();

        std::coroutine_handle<> returned;
        {
            thread_pool pool(1);
            auto ex = pool.get_executor();
            returned = ex.dispatch(coro_chain::from_address(&st));
        }

        BOOST_TEST(returned != probe_h);
        if(returned != probe_h)
            probe.release();
    }

    void
    testDispatchSymmetricTransfer()
    {
        // From a worker thread of the same pool, dispatch()
        // returns c.h for symmetric transfer and does not
        // enqueue the continuation.
        auto probe = make_probe();
        auto probe_h = probe.handle();
        chain_state st;
        st.bind_root(probe_h);
        st.arm_root();

        std::atomic<bool> done{false};
        std::coroutine_handle<> returned;

        {
            thread_pool pool(1);
            auto ex = pool.get_executor();

            run_async(ex, [&]{
                returned = ex.dispatch(coro_chain::from_address(&st));
                done.store(true);
            })(void_task());

            BOOST_TEST(wait_for([&]{ return done.load(); }));
        }

        // On symmetric transfer the returned handle equals the
        // target's handle and the probe is never enqueued.
        BOOST_TEST(returned == probe_h);

        // If the dispatch posted (buggy), the pool destructor's
        // drain_abandoned already destroyed probe_h; release so
        // the probe_coro dtor does not double-destroy.
        if(returned != probe_h)
            probe.release();
    }

    void
    testDispatchCrossPool()
    {
        // Worker threads of pool A are not workers of pool B:
        // dispatch() on B from an A worker must post, not
        // symmetric-transfer.
        auto probe = make_probe();
        auto probe_h = probe.handle();
        chain_state st;
        st.bind_root(probe_h);
        st.arm_root();

        std::atomic<bool> done{false};
        std::coroutine_handle<> returned;

        {
            thread_pool pool_a(1);
            thread_pool pool_b(1);
            auto ex_a = pool_a.get_executor();
            auto ex_b = pool_b.get_executor();

            run_async(ex_a, [&]{
                returned = ex_b.dispatch(coro_chain::from_address(&st));
                done.store(true);
            })(void_task());

            BOOST_TEST(wait_for([&]{ return done.load(); }));
        }

        BOOST_TEST(returned != probe_h);
        if(returned != probe_h)
            probe.release();
    }

    void
    testServiceManagement()
    {
        // thread_pool inherits service management from execution_context
        thread_pool pool(1);

        // Initially no services
        BOOST_TEST(!pool.has_service<test_service>());
        BOOST_TEST_EQ(pool.find_service<test_service>(), nullptr);

        // use_service creates if not present
        auto& svc = pool.use_service<test_service>();
        BOOST_TEST(pool.has_service<test_service>());

        // Returns same instance
        auto& svc2 = pool.use_service<test_service>();
        BOOST_TEST_EQ(&svc, &svc2);
    }

    void
    testMakeService()
    {
        thread_pool pool(1);

        // make_service with arguments
        auto& svc = pool.make_service<test_service>(42);
        BOOST_TEST_EQ(svc.value, 42);

        // Duplicate throws
        BOOST_TEST_THROWS(
            pool.make_service<test_service>(100),
            std::invalid_argument);

        // Original value unchanged
        BOOST_TEST_EQ(pool.find_service<test_service>()->value, 42);
    }

    void
    testConcurrentPost()
    {
        constexpr int num_threads = 8;
        constexpr int posts_per_thread = 10;
        std::vector<std::array<chain_state, posts_per_thread>> all_states(num_threads);
        for(auto& arr : all_states)
            for(auto& s : arr)
            {
                s.bind_root(std::noop_coroutine());
                s.arm_root();
            }

        thread_pool pool(4);
        auto ex = pool.get_executor();

        std::atomic<int> post_count{0};

        std::vector<std::thread> threads;
        threads.reserve(num_threads);

        for(int i = 0; i < num_threads; ++i)
        {
            threads.emplace_back([&ex, &post_count, states = all_states[i].data()]{
                // Multiple threads posting concurrently
                for(int j = 0; j < posts_per_thread; ++j)
                {
                    ex.post(coro_chain::from_address(&states[j]));
                    ++post_count;
                }
            });
        }

        for(auto& t : threads)
            t.join();

        // All posts should complete without issue
        BOOST_TEST_EQ(post_count.load(), num_threads * 10);
    }

    void
    testDefaultExecutor()
    {
        // Default-constructed executor
        thread_pool::executor_type ex;

        // Should be in a valid but unassociated state
        // (calling context() on it would be UB, so we don't test that)
        (void)ex;
    }

    void
    testThreadNaming()
    {
        // Test custom naming prefix (construction only)
        {
            thread_pool pool(2, "test-worker-");
            (void)pool.get_executor();
        }

        // Test empty prefix
        {
            thread_pool pool(1, "");
            (void)pool.get_executor();
        }

#if defined(BOOST_CAPY_TEST_CAN_GET_THREAD_NAME)
        // Verify default thread name from within pool thread
        {
            name_check_result result;
            auto nc = check_thread_name(result, "capy-pool-");
            chain_state st;
            st.bind_root(nc.h);
            st.arm_root();
            thread_pool pool(1);
            pool.get_executor().post(coro_chain::from_address(&st));

            BOOST_TEST(wait_for([&]{ return result.done.load(); }));
            BOOST_TEST(result.matches.load());
        }

        // Verify custom thread name from within pool thread
        {
            name_check_result result;
            auto nc = check_thread_name(result, "mypool-");
            chain_state st;
            st.bind_root(nc.h);
            st.arm_root();
            thread_pool pool(1, "mypool-");
            pool.get_executor().post(coro_chain::from_address(&st));

            BOOST_TEST(wait_for([&]{ return result.done.load(); }));
            BOOST_TEST(result.matches.load());
        }

        // Verify thread naming works with index suffix
        {
            name_check_result result;
            auto nc = check_thread_name(result, "idx-0");
            chain_state st;
            st.bind_root(nc.h);
            st.arm_root();
            thread_pool pool(1, "idx-");
            pool.get_executor().post(coro_chain::from_address(&st));

            BOOST_TEST(wait_for([&]{ return result.done.load(); }));
            BOOST_TEST(result.matches.load());
        }
#endif
    }

    void
    testJoinDrainsWork()
    {
        thread_pool pool(2);
        auto ex = pool.get_executor();
        std::atomic<int> count{0};

        constexpr int N = 50;
        for(int i = 0; i < N; ++i)
        {
            run_async(ex,
                [&]{ count.fetch_add(1); }
            )(void_task());
        }

        pool.join();
        BOOST_TEST_EQ(count.load(), N);
    }

    void
    testJoinNoWork()
    {
        // join() on a pool with no posted work returns promptly
        thread_pool pool(2);
        pool.join();
    }

    void
    testJoinNoThreadsStarted()
    {
        // join() without ever posting (lazy start never triggered)
        thread_pool pool(2);
        // Don't call get_executor() or post anything
        pool.join();
    }

    void
    testJoinIdempotent()
    {
        thread_pool pool(1);
        pool.join();
        pool.join();  // second call should be a no-op
    }

    void
    testStopThenJoin()
    {
        thread_pool pool(2);
        pool.stop();
        pool.join();  // should return immediately
    }

    void
    testStopInterruptsJoin()
    {
        thread_pool pool(2);
        auto ex = pool.get_executor();

        // Hold work guard to keep join() blocking
        auto guard = make_work_guard(ex);

        std::atomic<bool> join_returned{false};
        std::thread joiner([&]{
            pool.join();
            join_returned.store(true);
        });

        // Give join() time to block
        std::this_thread::sleep_for(
            std::chrono::milliseconds(50));
        BOOST_TEST(!join_returned.load());

        // stop() should interrupt the blocking join()
        pool.stop();

        joiner.join();
        BOOST_TEST(join_returned.load());
    }

    void
    testDestructorAbandonsPending()
    {
        // Verify the destructor doesn't hang when work items
        // are genuinely queued but unprocessed. We block the
        // single worker thread with a spinning callback, then
        // post items that pile up in the queue. After releasing
        // the worker, the destructor's stop() causes it to exit
        // without draining the queue.
        {
            std::atomic<bool> busy{false};
            std::atomic<bool> release{false};
            std::array<chain_state, 50> states;

            thread_pool pool(1);
            auto ex = pool.get_executor();

            // Block the worker via run_async callback
            run_async(ex, [&]{
                busy.store(true);
                while(!release.load())
                    std::this_thread::yield();
            })(void_task());

            // Wait until worker is executing our callback
            while(!busy.load())
                std::this_thread::yield();

            // Queue items that can't be processed yet
            for(int i = 0; i < 50; ++i)
            {
                states[i].bind_root(std::noop_coroutine());
                states[i].arm_root();
                ex.post(coro_chain::from_address(&states[i]));
            }

            // Release worker, then pool destructs immediately.
            // stop() races with the worker — pending items
            // are abandoned and destroyed by ~impl().
            release.store(true);
        }
    }

    void
    testStopCallbackPostBack()
    {
        // Cancel a suspended task via stop_token, then let the
        // pool destruct. stop_only_awaitable uses resume_via_post
        // so the coroutine resumes on a pool thread, not on the
        // thread that calls request_stop().
        {
            thread_pool pool(1);
            auto ex = pool.get_executor();
            std::stop_source ss;

            auto make_task = []() -> task<void> {
                co_await stop_only_awaitable{};
            };

            run_async(ex, ss.get_token())(make_task());

            std::this_thread::sleep_for(
                std::chrono::milliseconds(50));

            ss.request_stop();
        }
    }

    void
    testStopCallbackWithJoin()
    {
        // Cancel a suspended task, then join() the pool.
        // Verifies work counting and join() interact correctly
        // with stop_callback cancellation.
        {
            thread_pool pool(1);
            auto ex = pool.get_executor();
            std::stop_source ss;

            auto make_task = []() -> task<void> {
                co_await stop_only_awaitable{};
            };

            run_async(ex, ss.get_token())(make_task());

            std::this_thread::sleep_for(
                std::chrono::milliseconds(50));

            ss.request_stop();
            pool.join();
        }
    }

    void
    testStopCallbackRepeated()
    {
        // Stress test: repeated cancel + pool destruction cycles.
        for(int iter = 0; iter < 50; ++iter)
        {
            thread_pool pool(2);
            auto ex = pool.get_executor();
            std::stop_source ss;

            auto make_task = []() -> task<void> {
                co_await stop_only_awaitable{};
            };

            for(int i = 0; i < 5; ++i)
                run_async(ex, ss.get_token())(make_task());

            std::this_thread::sleep_for(
                std::chrono::milliseconds(10));

            ss.request_stop();
        }
    }

    void
    testWorkGuardKeepsPoolAlive()
    {
        thread_pool pool(1);
        auto ex = pool.get_executor();
        std::atomic<bool> join_returned{false};

        auto guard = make_work_guard(ex);

        std::thread joiner([&]{
            pool.join();
            join_returned.store(true);
        });

        // Give join() time to block
        std::this_thread::sleep_for(
            std::chrono::milliseconds(50));
        BOOST_TEST(!join_returned.load());

        // Releasing the guard should allow join() to complete
        guard.reset();

        joiner.join();
        BOOST_TEST(join_returned.load());
    }

    void
    testJoinWithRunAsync()
    {
        thread_pool pool(2);
        auto ex = pool.get_executor();
        std::atomic<int> result{0};

        run_async(ex,
            [&](int v){ result.store(v); }
        )(returns_int(42));

        pool.join();
        BOOST_TEST_EQ(result.load(), 42);
    }

    static task<void>
    hop_and_count(
        thread_pool::executor_type worker_ex, std::atomic<int>& count)
    {
        count += co_await boost::capy::run(worker_ex)(returns_int(1));
    }

    void
    testForeignPostAfterJoin()
    {
        // The worker pool's thread posts the continuation back into a
        // pool that joins and dies immediately after the work drains,
        // exercising the window where the poster is still inside
        // post() during destruction.
        thread_pool worker(1);
        auto worker_ex = worker.get_executor();
        std::atomic<int> count{0};

        for(int i = 0; i < 50; ++i)
        {
            thread_pool pool(1);
            run_async(pool.get_executor())(
                hop_and_count(worker_ex, count));
            pool.join();
        }

        BOOST_TEST_EQ(count.load(), 50);
        worker.join();
    }

    // A first post racing join() either starts threads join() then
    // joins, or starts none; the destructor never meets a running one.
    // A thread left running fails the test by terminating the process.
    void
    testJoinRacesFirstPost()
    {
        for(int i = 0; i < 200; ++i)
        {
            chain_state st;
            st.bind_root(std::noop_coroutine());
            st.arm_root();
            thread_pool pool(4);
            std::atomic<bool> go{false};
            std::thread t([&]{
                while(!go.load())
                {
                }
                pool.get_executor().post(coro_chain::from_address(&st));
            });
            go.store(true);
            pool.join();
            t.join();
        }
    }

    // A stop() on another thread is done with the pool before the join()
    // it releases can return and let the pool be destroyed. Touching the
    // destroyed pool shows only under a sanitizer.
    void
    testStopRacesJoinAndDestroy()
    {
        for(int i = 0; i < 300; ++i)
        {
            std::thread t;
            {
                auto pool = std::make_unique<thread_pool>(1);
                auto ex = pool->get_executor();
                ex.on_work_started();
                std::atomic<bool> go{false};
                t = std::thread([p = pool.get(), &go]{
                    while(!go.load())
                    {
                    }
                    p->stop();
                });
                go.store(true);
                pool->join();
                pool.reset();
            }
            t.join();
        }
    }

    // join() waiting on counted work must not stop the first post from
    // starting the threads that work needs. Nothing shows when join()
    // is entered, so only iterations where it is already waiting when
    // the post arrives exercise that.
    void
    testJoinWaitingThenFirstPost()
    {
        for(int i = 0; i < 20; ++i)
        {
            thread_pool pool(2);
            auto ex = pool.get_executor();
            auto guard = std::make_unique<
                work_guard<thread_pool::executor_type>>(ex);
            std::atomic<bool> joining{false};
            std::mutex m;
            std::condition_variable cv;
            bool joined = false;
            std::thread j([&]{
                joining.store(true);
                pool.join();
                std::lock_guard<std::mutex> lk(m);
                joined = true;
                cv.notify_all();
            });
            while(!joining.load())
                std::this_thread::yield();
            std::atomic<bool> ran{false};
            auto t = [](std::atomic<bool>& r) -> task<void>
            {
                r.store(true);
                co_return;
            };
            run_async(ex)(t(ran));
            guard.reset();
            bool ok;
            {
                // Only a watchdog: a broken pool never returns from join().
                std::unique_lock<std::mutex> lk(m);
                ok = cv.wait_for(lk, std::chrono::seconds(30),
                    [&]{ return joined; });
            }
            BOOST_TEST(ok);
            BOOST_TEST(ran.load());
            if(!ok)
                pool.stop();
            j.join();
        }
    }

    // The last work count released from a foreign thread is done with
    // the pool before join() can see it reach zero. Touching the
    // destroyed pool shows only under a sanitizer.
    void
    testForeignWorkFinishedRacesJoin()
    {
        for(int i = 0; i < 500; ++i)
        {
            std::thread t;
            {
                auto pool = std::make_unique<thread_pool>(1);
                auto ex = pool->get_executor();
                ex.on_work_started();
                std::atomic<bool> go{false};
                t = std::thread([ex, &go]{
                    while(!go.load())
                    {
                    }
                    ex.on_work_finished();
                });
                go.store(true);
                pool->join();
                pool.reset();
            }
            t.join();
        }
    }

    // A chain whose root runs on a live pool, torn down from another
    // thread, comes down once with every frame freed, and the pool's
    // work is released so join() returns.
    void
    testTeardownFromAnotherThreadWithLiveRoot()
    {
        alloc_counts st;
        int child_down = 0, parent_down = 0, handler_down = 0;
        parked slot;
        std::binary_semaphore parked{0};
        thread_pool pool(1);
        auto child = [&](destroy_count_t) -> task<void>
        {
            co_await signal_park{&slot, &parked};
        };
        auto parent = [&](destroy_count_t) -> task<void>
        {
            co_await child(destroy_count_t(child_down));
        };
        run_async(pool.get_executor(), counting_allocator<std::byte>(st),
            [d = destroy_count_t(handler_down)] { BOOST_TEST(false); },
            [](std::exception_ptr) { BOOST_TEST(false); })(
            parent(destroy_count_t(parent_down)));
        // Bounds a hang, not a timing assertion.
        if(!BOOST_TEST(parked.try_acquire_for(std::chrono::seconds(30))))
            return;

        slot.reset();
        pool.join();
        BOOST_TEST_EQ(child_down, 1);
        BOOST_TEST_EQ(parent_down, 1);
        BOOST_TEST_EQ(handler_down, 1);
        BOOST_TEST(st.allocs.load() > 0);
        BOOST_TEST(st.balanced());
    }

    // A frame destroyed while the pool shuts down may create a service.
    // That service is shut down as it is created, and the drain destroys
    // the work it gives up before the services made before the teardown
    // are destroyed.
    void
    testServiceCreatedDuringDrain()
    {
        int down = 0;
        int seen = -1;
        auto probe = [](destroy_count_t) -> task<void> { co_return; };
        auto maker = [](poster_maker) -> task<void> { co_return; };
        auto p = probe(destroy_count_t(down));
        chain_state probe_st, maker_st;
        probe_st.bind_root(p.handle());
        probe_st.arm_root();
        p.release();
        auto probe_c = coro_chain::from_address(&probe_st);
        coro_chain maker_c;
        {
            thread_pool pool(1);
            auto m = maker(poster_maker(pool, probe_c));
            maker_st.bind_root(m.handle());
            maker_st.arm_root();
            m.release();
            maker_c = coro_chain::from_address(&maker_st);
            pool.make_service<late_poster>(pool.get_executor(), maker_c);
            pool.make_service<teardown_witness>(down, seen);
        }
        BOOST_TEST_EQ(seen, 1);
        BOOST_TEST_EQ(down, 1);
    }

#if !defined(_WIN32) && !defined(NDEBUG)
    // A service whose destructor posts breaks the contract, and the work
    // it posts is still destroyed. If destroying that work creates a
    // service whose destructor posts too, that service would outlive the
    // pool's queue, so a debug build stops the program instead.
    void
    testServiceCreatedAfterDestroyAsserts()
    {
        BOOST_TEST(aborts([] {
            auto probe = [](destroy_count_t) -> task<void> { co_return; };
            auto maker = [](dtor_poster_maker) -> task<void> { co_return; };
            int down = 0;
            auto p = probe(destroy_count_t(down));
            chain_state probe_st, maker_st;
            probe_st.bind_root(p.handle());
            probe_st.arm_root();
            p.release();
            auto probe_c = coro_chain::from_address(&probe_st);
            coro_chain maker_c;
            thread_pool pool(1);
            auto m = maker(dtor_poster_maker(pool, probe_c));
            maker_st.bind_root(m.handle());
            maker_st.arm_root();
            m.release();
            maker_c = coro_chain::from_address(&maker_st);
            pool.make_service<dtor_poster>(pool.get_executor(), maker_c);
        }));
    }
#endif

    // A started chain whose leaf is queued when the pool is destroyed
    // comes down there, on another thread than its child was made on,
    // with every frame freed.
    void
    testDestroyDrainsParentedChain()
    {
        alloc_counts st;
        int child_down = 0, parent_down = 0, handler_down = 0;
        parked slot;
        std::binary_semaphore parked{0};
        coro_chain c;
        {
            thread_pool pool(1);
            auto child = [&](destroy_count_t) -> task<void>
            {
                co_await signal_park{&slot, &parked};
            };
            auto parent = [&](destroy_count_t) -> task<void>
            {
                co_await child(destroy_count_t(child_down));
            };
            run_async(pool.get_executor(), counting_allocator<std::byte>(st),
                [d = destroy_count_t(handler_down)] { BOOST_TEST(false); },
                [](std::exception_ptr) { BOOST_TEST(false); })(
                parent(destroy_count_t(parent_down)));
            // Bounds a hang, not a timing assertion.
            if(!BOOST_TEST(parked.try_acquire_for(std::chrono::seconds(30))))
                return;
            c = slot.take();
            pool.make_service<late_poster>(pool.get_executor(), c);
        }
        BOOST_TEST_EQ(child_down, 1);
        BOOST_TEST_EQ(parent_down, 1);
        BOOST_TEST_EQ(handler_down, 1);
        BOOST_TEST(st.allocs > 0);
        BOOST_TEST(st.balanced());
    }

    // Work posted while the pool's services shut down is destroyed with
    // the pool rather than left queued.
    void
    testPostDuringShutdownDestroyed()
    {
        int down = 0;
        auto probe = [](destroy_count_t) -> task<void> { co_return; };
        auto t = probe(destroy_count_t(down));
        chain_state st;
        st.bind_root(t.handle());
        st.arm_root();
        t.release();
        auto c = coro_chain::from_address(&st);
        {
            thread_pool pool(1);
            pool.make_service<late_poster>(pool.get_executor(), c);
        }
        BOOST_TEST_EQ(down, 1);
    }

    // A service should not post from its destructor, but work one posts
    // anyway is still destroyed with the pool.
    void
    testPostFromServiceDestructorDestroyed()
    {
        int down = 0;
        auto probe = [](destroy_count_t) -> task<void> { co_return; };
        auto t = probe(destroy_count_t(down));
        chain_state st;
        st.bind_root(t.handle());
        st.arm_root();
        t.release();
        auto c = coro_chain::from_address(&st);
        {
            thread_pool pool(1);
            pool.make_service<dtor_poster>(pool.get_executor(), c);
        }
        BOOST_TEST_EQ(down, 1);
    }

    // Work a service's own thread posts while the service shuts down is
    // destroyed with the pool, none of it lost.
    void
    testPostFromServiceThreadAtShutdown()
    {
        constexpr int n = 16;
        int down = 0;
        auto probe = [](destroy_count_t) -> task<void> { co_return; };
        std::array<chain_state, n> states;
        std::vector<coro_chain> cs;
        cs.reserve(n);
        for(int i = 0; i < n; ++i)
        {
            auto t = probe(destroy_count_t(down));
            states[i].bind_root(t.handle());
            states[i].arm_root();
            t.release();
            cs.push_back(coro_chain::from_address(&states[i]));
        }
        {
            thread_pool pool(1);
            pool.make_service<shutdown_poster>(pool.get_executor(), cs);
        }
        BOOST_TEST_EQ(down, n);
    }

    void
    testTarget()
    {
        thread_pool pool(1);
        execution_context& ctx = pool;
        BOOST_TEST(ctx.target<thread_pool>() == &pool);
        execution_context const& cctx = pool;
        BOOST_TEST(cctx.target<thread_pool>() == &pool);
    }

    static task<void>
    park_then_count(
        async_event& ev,
        std::atomic<bool>& parked,
        std::atomic<int>& done)
    {
        parked = true;
        std::ignore = co_await ev.wait();
        ++done;
    }

    static task<void>
    set_event(async_event& ev)
    {
        ev.set();
        co_return;
    }

    void
    testReplaceFrameAllocatorWithParkedTask()
    {
        thread_pool pool(1);
        async_event ev;
        std::atomic<bool> parked{false};
        std::atomic<int> done{0};
        run_async(pool.get_executor())(park_then_count(ev, parked, done));
        BOOST_TEST(wait_for([&]{ return parked.load(); }));

        pool.set_frame_allocator(get_recycling_memory_resource());

        run_async(pool.get_executor())(set_event(ev));
        pool.join();
        BOOST_TEST_EQ(done.load(), 1);
    }

    void
    testReplaceFrameAllocatorWithQueuedTask()
    {
        // The queued task's frame may be destroyed by the pool's
        // destructor, after the replacement, through the old resource.
        std::atomic<bool> busy{false};
        std::atomic<bool> release{false};
        std::atomic<int> ran{0};
        {
            thread_pool pool(1);
            auto ex = pool.get_executor();
            run_async(ex, [&]{
                busy = true;
                while(!release)
                    std::this_thread::yield();
            })(void_task());
            BOOST_TEST(wait_for([&]{ return busy.load(); }));

            run_async(ex, [&]{ ++ran; })(void_task());
            pool.set_frame_allocator(get_recycling_memory_resource());
            release = true;
        }
        BOOST_TEST_LE(ran.load(), 1);
    }

    void
    run()
    {
        testTarget();
        testConstruct();
        testGetExecutor();
        testContext();
        testExecutorEquality();
        testPostWork();
        testWorkCounting();
        testDispatch();
        testDispatchSymmetricTransfer();
        testDispatchCrossPool();
        testServiceManagement();
        testMakeService();
        testConcurrentPost();
        testDefaultExecutor();
        testThreadNaming();
        testJoinDrainsWork();
        testJoinNoWork();
        testJoinNoThreadsStarted();
        testJoinIdempotent();
        testStopThenJoin();
        testStopInterruptsJoin();
        testDestructorAbandonsPending();
        testStopCallbackPostBack();
        testStopCallbackWithJoin();
        testStopCallbackRepeated();
        testWorkGuardKeepsPoolAlive();
        testJoinWithRunAsync();
        testForeignPostAfterJoin();
        testPostDuringShutdownDestroyed();
        testPostFromServiceDestructorDestroyed();
        testPostFromServiceThreadAtShutdown();
        testDestroyDrainsParentedChain();
        testServiceCreatedDuringDrain();
#if !defined(_WIN32) && !defined(NDEBUG)
        testServiceCreatedAfterDestroyAsserts();
#endif
        testTeardownFromAnotherThreadWithLiveRoot();
        testJoinRacesFirstPost();
        testJoinWaitingThenFirstPost();
        testStopRacesJoinAndDestroy();
        testForeignWorkFinishedRacesJoin();
        testReplaceFrameAllocatorWithParkedTask();
        testReplaceFrameAllocatorWithQueuedTask();
    }
};

TEST_SUITE(
    thread_pool_test,
    "boost.capy.thread_pool");

} // capy
} // boost
