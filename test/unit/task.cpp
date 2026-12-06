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
#include <boost/capy/task.hpp>

#include <boost/capy/ex/async_waker.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/ex/run.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/this_coro.hpp>
#include <boost/capy/test/run_blocking.hpp>

#include "death_test.hpp"
#include "test_helpers.hpp"

#include <cstdlib>

#include <atomic>
#include <chrono>
#include <memory>
#include <semaphore>
#include <thread>
#include <memory_resource>
#include <queue>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace boost {
namespace capy {

static_assert(ContextAwaitable<task<void>>);
static_assert(ContextAwaitable<task<int>>);
static_assert(ContextRunnable<task<void>>);
static_assert(ContextRunnable<task<int>>);
static_assert(sizeof(task<void>) == sizeof(void*));
static_assert(sizeof(task<int>) == sizeof(void*));

// Verify set_continuation/set_environment are part of ContextRunnable
static_assert(requires(task<void>::promise_type& p) {
    { p.set_continuation(std::coroutine_handle<>{}) } noexcept;
    { p.set_environment(static_cast<await_context const*>(nullptr)) } noexcept;
});
static_assert(requires(task<int>::promise_type& p) {
    { p.set_continuation(std::coroutine_handle<>{}) } noexcept;
    { p.set_environment(static_cast<await_context const*>(nullptr)) } noexcept;
});

/** Tracking executor that logs dispatch calls with an ID.
    Uses pointers to external storage to allow copying.
*/
struct tracking_executor
{
    int id;
    int* dispatch_count_;
    std::vector<int>* dispatch_log;
    test_io_context* ctx_ = nullptr;

    tracking_executor(int id_, int& count, std::vector<int>* log = nullptr)
        : id(id_)
        , dispatch_count_(&count)
        , dispatch_log(log)
    {
    }

    bool operator==(tracking_executor const& other) const noexcept
    {
        return id == other.id && dispatch_count_ == other.dispatch_count_;
    }

    execution_context& context() const noexcept
    {
        return ctx_ ? *ctx_ : default_test_io_context();
    }

    void on_work_started() const noexcept {}
    void on_work_finished() const noexcept {}

    std::coroutine_handle<> dispatch(coro_chain&& c) const
    {
        ++(*dispatch_count_);
        if (dispatch_log)
            dispatch_log->push_back(id);
        return c.release_handle();
    }

    void post(coro_chain&& c) const
    {
        c.resume();
    }
};

static_assert(Executor<tracking_executor>);

namespace {

// Parks at the bottom of a chain `depth` frames above the leaf.
task<void>
nest_chain(
    int depth, parked* slot, int* down, destroy_count_t)
{
    if(depth == 0)
        co_await park_awaitable{slot};
    else
        co_await nest_chain(depth - 1, slot, down, destroy_count_t(*down));
}

} // namespace

struct task_test
{
    // Assigning over a task that is not awaited destroys the frame
    // it held.
    void testMoveAssignDestroysHeldFrame()
    {
        int a_down = 0, b_down = 0;
        auto body = [](destroy_count_t) -> task<void> { co_return; };
        {
            auto t = body(destroy_count_t(a_down));
            t = body(destroy_count_t(b_down));
            BOOST_TEST_EQ(a_down, 1);
            BOOST_TEST_EQ(b_down, 0);
        }
        BOOST_TEST_EQ(b_down, 1);
    }

#if !defined(_WIN32)
    void testDestroyLentTaskTerminates()
    {
        BOOST_TEST(terminates([] {
            parked slot;
            int n = 0;
            test_executor ex(n);
            await_context env{executor_ref(ex), {}, nullptr};
            auto t = [](parked* s) -> task<void> {
                co_await park_awaitable{s};
            }(&slot);
            lend(t, env);
            // destructor runs with the frame lent and suspended
        }));
    }

    void testMoveAssignOverLentTaskTerminates()
    {
        BOOST_TEST(terminates([] {
            parked slot;
            int n = 0;
            test_executor ex(n);
            await_context env{executor_ref(ex), {}, nullptr};
            auto body = [](parked* s) -> task<void> {
                co_await park_awaitable{s};
            };
            auto t = body(&slot);
            lend(t, env);
            t = body(&slot);
            std::_Exit(0); // must not be reached
        }));
    }

    void testDestroyUnstartedOrFinishedTaskIsFine()
    {
        BOOST_TEST(exits_cleanly([] {
            auto body = []() -> task<void> { co_return; };
            { auto t = body(); }               // never started
            int n = 0;
            test_executor ex(n);
            await_context env{executor_ref(ex), {}, nullptr};
            auto t = body();
            lend(t, env);                     // runs to final_suspend
            return t.handle().done();
        }));                                   // finished frame destroyed
    }
#endif

    static task<int>
    returns_int()
    {
        co_return 42;
    }

    static task<std::string>
    returns_string()
    {
        co_return "hello";
    }

    void
    testReturnValue()
    {
        // task returning int
        {
            int result = 0;
            test::run_blocking([&](int v) { result = v; })(returns_int());
            BOOST_TEST_EQ(result, 42);
        }

        // task returning string
        {
            std::string result;
            test::run_blocking([&](std::string v) { result = std::move(v); })(returns_string());
            BOOST_TEST_EQ(result, "hello");
        }
    }

    static task<int>
    throws_exception()
    {
        throw test_exception("test error");
        co_return 0;
    }

    static task<int>
    throws_std_exception()
    {
        throw std::runtime_error("runtime error");
        co_return 0;
    }

    void
    testException()
    {
        // task that throws custom exception
        {
            BOOST_TEST_THROWS(test::run_blocking()(throws_exception()), test_exception);
        }

        // task that throws std::runtime_error
        {
            BOOST_TEST_THROWS(test::run_blocking()(throws_std_exception()), std::runtime_error);
        }
    }

    static task<int>
    inner_task_value()
    {
        co_return 100;
    }

    static task<int>
    outer_task_awaits_inner()
    {
        int v = co_await inner_task_value();
        co_return v + 1;
    }

    static task<int>
    inner_task_throws()
    {
        throw test_exception("inner exception");
        co_return 0;
    }

    static task<int>
    outer_task_awaits_throwing_inner()
    {
        int v = co_await inner_task_throws();
        co_return v + 1;
    }

    static task<int>
    outer_task_catches_inner_exception()
    {
        try
        {
            (void)co_await inner_task_throws();
            co_return -1;
        }
        catch (test_exception const&)
        {
            co_return 999;
        }
    }

    static task<int>
    chained_tasks()
    {
        auto inner = []() -> task<int> {
            co_return 10;
        };

        auto middle = [&]() -> task<int> {
            int v = co_await inner();
            co_return v * 2;
        };

        int v = co_await middle();
        co_return v + 5;
    }

    void
    testTaskAwaitsTask()
    {
        // outer task awaits inner task with value
        {
            int result = 0;
            test::run_blocking([&](int v) { result = v; })(outer_task_awaits_inner());
            BOOST_TEST_EQ(result, 101);
        }

        // outer task awaits inner task that throws
        {
            BOOST_TEST_THROWS(test::run_blocking()(outer_task_awaits_throwing_inner()), test_exception);
        }

        // outer task catches exception from inner task
        {
            int result = 0;
            test::run_blocking([&](int v) { result = v; })(outer_task_catches_inner_exception());
            BOOST_TEST_EQ(result, 999);
        }

        // chained tasks (3 levels)
        {
            int result = 0;
            test::run_blocking([&](int v) { result = v; })(chained_tasks());
            BOOST_TEST_EQ(result, 25);
        }
    }

    static task<int>
    catch_and_throw_different()
    {
        try
        {
            co_await inner_task_throws();
        }
        catch (test_exception const&)
        {
            throw std::runtime_error("replaced exception");
        }
        co_return 0;
    }

    static task<int>
    throws_after_checking_stop()
    {
        auto token = (co_await this_coro::environment)->stop_token;
        if (token.stop_requested())
            throw test_exception("stopped and throwing");
        co_return 42;
    }

    void
    testDestroyedTaskWithException()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        await_context env{executor_ref(ex), {}, nullptr};

        // Value task: exception stored but never observed
        {
            auto t = throws_exception();
            auto h = t.handle();
            t.release();
            h.promise().set_environment(&env);
            while (!h.done())
                h.resume();
            BOOST_TEST(h.promise().exception() != nullptr);
            h.destroy();
        }

        // Void task: exception stored but never observed
        {
            auto t = void_task_throws();
            auto h = t.handle();
            t.release();
            h.promise().set_environment(&env);
            while (!h.done())
                h.resume();
            BOOST_TEST(h.promise().exception() != nullptr);
            h.destroy();
        }

        // Never-started task destroyed via RAII
        {
            auto t = throws_exception();
            (void)t;
        }
    }

    void
    testExceptionReplacedInCatch()
    {
        // Catch one exception type, throw a different type
        {
            BOOST_TEST_THROWS(
                test::run_blocking()(catch_and_throw_different()),
                std::runtime_error);
        }

        // Verify the replacement message propagates
        {
            try
            {
                test::run_blocking()(catch_and_throw_different());
                BOOST_TEST(false);
            }
            catch (std::runtime_error const& e)
            {
                BOOST_TEST_EQ(
                    std::string(e.what()),
                    "replaced exception");
            }
            catch (...)
            {
                BOOST_TEST(false);
            }
        }
    }

    void
    testExceptionWithCancellation()
    {
        // Exception thrown after observing stop request
        {
            int dispatch_count = 0;
            test_executor ex(dispatch_count);
            bool caught_exception = false;
            std::stop_source source;
            source.request_stop();

            run_async(ex, source.get_token(),
                [](int) { BOOST_TEST(false); },
                [&](std::exception_ptr ep) {
                    try {
                        std::rethrow_exception(ep);
                    } catch (test_exception const&) {
                        caught_exception = true;
                    }
                })(throws_after_checking_stop());

            BOOST_TEST(caught_exception);
        }

        // Exception in nested task while stop is requested
        {
            int dispatch_count = 0;
            test_executor ex(dispatch_count);
            bool caught_exception = false;
            std::stop_source source;
            source.request_stop();

            run_async(ex, source.get_token(),
                [](int) { BOOST_TEST(false); },
                [&](std::exception_ptr ep) {
                    try {
                        std::rethrow_exception(ep);
                    } catch (test_exception const&) {
                        caught_exception = true;
                    }
                })([]() -> task<int> {
                    co_return co_await throws_after_checking_stop();
                }());

            BOOST_TEST(caught_exception);
        }
    }

    void
    testMoveOperations()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        await_context env{executor_ref(ex), {}, nullptr};

        // move constructor
        {
            auto t1 = returns_int();
            auto h1 = t1.handle();
            t1.release();
            BOOST_TEST(h1);

            // Re-wrap for move test
            task<int> t2(std::move(t1));
            // t1 is now moved-from, t2 should be empty since t1 was released
            BOOST_TEST(!t2.handle());

            h1.promise().set_environment(&env);
            while (!h1.done())
                h1.resume();
            BOOST_TEST_EQ(*h1.promise().result_, 42);
            h1.destroy();
        }

        // release()
        {
            auto t = returns_int();
            auto h = t.handle();
            t.release();
            BOOST_TEST(h);
            BOOST_TEST(!t.handle());

            h.promise().set_environment(&env);
            while (!h.done())
                h.resume();
            auto& result = h.promise().result_;
            BOOST_TEST(result.has_value());
            BOOST_TEST_EQ(*result, 42);

            h.destroy();
        }
    }

    void
    testAwaitReady()
    {
        auto t = returns_int();
        BOOST_TEST(!t.await_ready());
    }

    // task<void> tests

    static task<void>
    void_task_basic()
    {
        co_return;
    }

    static task<void>
    void_task_throws()
    {
        throw test_exception("void task exception");
        co_return;
    }

    void
    testVoidTaskBasic()
    {
        test::run_blocking()(void_task_basic());
    }

    void
    testVoidTaskException()
    {
        BOOST_TEST_THROWS(test::run_blocking()(void_task_throws()), test_exception);
    }

    static task<void>
    void_task_awaits_value()
    {
        int v = co_await returns_int();
        (void)v;
        co_return;
    }

    static task<void>
    void_task_awaits_void()
    {
        co_await void_task_basic();
        co_return;
    }

    void
    testVoidTaskAwaits()
    {
        // void task awaits value-returning task
        {
            test::run_blocking()(void_task_awaits_value());
        }

        // void task awaits another void task
        {
            test::run_blocking()(void_task_awaits_void());
        }
    }

    static task<void>
    void_task_chain_step()
    {
        co_return;
    }

    static task<void>
    void_task_chain()
    {
        co_await void_task_chain_step();
        co_await void_task_chain_step();
        co_await void_task_chain_step();
        co_return;
    }

    void
    testVoidTaskChain()
    {
        test::run_blocking()(void_task_chain());
    }

    void
    testVoidTaskMove()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        await_context env{executor_ref(ex), {}, nullptr};

        auto t1 = void_task_basic();
        auto h = t1.handle();
        t1.release();
        BOOST_TEST(h);

        task<void> t2(std::move(t1));
        // t1 was already released, t2 should be empty
        BOOST_TEST(!t2.handle());

        h.promise().set_environment(&env);
        while (!h.done())
            h.resume();
        h.destroy();
    }

    void
    testNoDispatcherRunsInline()
    {
        int result = 0;
        test::run_blocking([&](int v) { result = v; })(chained_tasks());
        BOOST_TEST_EQ(result, 25);
    }

    void
    testFinalSuspendUsesDispatcher()
    {
        // Test that when child task completes, it resumes parent via executor
        std::vector<int> log;
        int dispatch_count = 0;
        tracking_executor ex(1, dispatch_count, &log);

        bool completed = false;
        int result = 0;

        // Simple child that just returns a value
        auto child = []() -> task<int> {
            co_return 42;
        };

        // Parent awaits child, then does work
        auto parent = [child]() -> task<int> {
            int v = co_await child();  // child's final_suspend should use executor
            co_return v + 1;
        };

        run_async(ex,
            [&](int v) {
                result = v;
                completed = true;
            },
            [](std::exception_ptr) {})(parent());

        BOOST_TEST(completed);
        BOOST_TEST_EQ(result, 43);
        // Child's completion should dispatch through the executor
        BOOST_TEST_GE(dispatch_count, 1);
    }

    // run_async() tests (replacing old spawn() tests)

    void
    testAsyncRunValueTask()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        bool completed = false;
        int result = 0;

        auto compute = []() -> task<int> {
            co_return 42;
        };

        run_async(ex,
            [&](int v) {
                result = v;
                completed = true;
            },
            [](std::exception_ptr) {})(compute());

        BOOST_TEST(completed);
        BOOST_TEST_EQ(result, 42);
        BOOST_TEST_GE(dispatch_count, 1);
    }

    void
    testAsyncRunVoidTask()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        bool task_done = false;
        bool completed = false;

        auto do_work = [&task_done]() -> task<void> {
            task_done = true;
            co_return;
        };

        run_async(ex,
            [&]() { completed = true; },
            [](std::exception_ptr) {})(do_work());

        BOOST_TEST(completed);
        BOOST_TEST(task_done);
        BOOST_TEST_GE(dispatch_count, 1);
    }

    void
    testAsyncRunTaskWithException()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        bool completed = false;
        bool caught_exception = false;

        auto throwing_task = []() -> task<int> {
            throw_test_exception("run_async test");
            co_return 0;
        };

        run_async(ex,
            [&](int) { completed = true; },
            [&](std::exception_ptr ep) {
                try {
                    std::rethrow_exception(ep);
                } catch (test_exception const&) {
                    caught_exception = true;
                }
            })(throwing_task());

        BOOST_TEST(!completed);
        BOOST_TEST(caught_exception);
    }

    void
    testAsyncRunVoidTaskWithException()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        bool completed = false;
        bool caught_exception = false;

        auto throwing_void_task = []() -> task<void> {
            throw_test_exception("void run_async exception");
            co_return;
        };

        run_async(ex,
            [&]() { completed = true; },
            [&](std::exception_ptr ep) {
                try {
                    std::rethrow_exception(ep);
                } catch (test_exception const&) {
                    caught_exception = true;
                }
            })(throwing_void_task());

        BOOST_TEST(!completed);
        BOOST_TEST(caught_exception);
    }

    void
    testAsyncRunWithNestedAwaits()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        bool completed = false;
        int result = 0;

        auto inner = []() -> task<int> {
            co_return 10;
        };

        auto outer = [inner]() -> task<int> {
            int a = co_await inner();
            int b = co_await inner();
            co_return a + b;
        };

        run_async(ex,
            [&](int v) {
                result = v;
                completed = true;
            },
            [](std::exception_ptr) {})(outer());

        BOOST_TEST(completed);
        BOOST_TEST_EQ(result, 20);
    }

    void
    testAsyncRunChained()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        int sum = 0;

        auto task1 = []() -> task<int> { co_return 1; };
        auto task2 = []() -> task<int> { co_return 2; };
        auto task3 = []() -> task<int> { co_return 3; };

        run_async(ex, [&](int v) { sum += v; }, [](std::exception_ptr) {})(task1());
        run_async(ex, [&](int v) { sum += v; }, [](std::exception_ptr) {})(task2());
        run_async(ex, [&](int v) { sum += v; }, [](std::exception_ptr) {})(task3());

        BOOST_TEST_EQ(sum, 6);
    }

    void
    testAsyncRunErrorHandler()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        bool caught = false;
        std::string error_msg;

        auto failing = []() -> task<int> {
            throw std::runtime_error("specific error");
            co_return 0;
        };

        run_async(ex,
            [](int) {},
            [&](std::exception_ptr ep) {
                try {
                    std::rethrow_exception(ep);
                } catch (std::runtime_error const& e) {
                    error_msg = e.what();
                    caught = true;
                }
            })(failing());

        BOOST_TEST(caught);
        BOOST_TEST_EQ(error_msg, "specific error");
    }

    void
    testAsyncRunFireAndForget()
    {
        // Test fire-and-forget mode (default handler)
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        std::atomic<bool> task_ran{false};

        auto simple_task = [&task_ran]() -> task<void> {
            task_ran = true;
            co_return;
        };

        run_async(ex)(simple_task());

        BOOST_TEST(task_ran.load());
    }

    void
    testAsyncRunSingleHandler()
    {
        // Test single handler that handles both success and exception
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        bool success_called = false;
        bool exception_called = false;

        struct overloaded_handler
        {
            bool* success;
            bool* exception;

            void operator()(int v)
            {
                (void)v;
                *success = true;
            }

            void operator()(std::exception_ptr)
            {
                *exception = true;
            }
        };

        auto success_task = []() -> task<int> {
            co_return 42;
        };

        run_async(ex,
            overloaded_handler{&success_called, &exception_called})(success_task());

        BOOST_TEST(success_called);
        BOOST_TEST(!exception_called);
    }

    //------------------------------------------------------
    // Memory allocation tests - TLS restoration pattern
    //------------------------------------------------------

    /** Tracking frame allocator that logs allocation/deallocation events.
    */
    template<class T = std::byte>
    struct tracking_frame_allocator
    {
        using value_type = T;

        template<class U>
        struct rebind { using other = tracking_frame_allocator<U>; };

        int id;
        int* alloc_count;
        int* dealloc_count;
        std::vector<int>* alloc_log;

        tracking_frame_allocator(int id_, int* ac, int* dc, std::vector<int>* log)
            : id(id_), alloc_count(ac), dealloc_count(dc), alloc_log(log) {}

        template<class U>
        tracking_frame_allocator(const tracking_frame_allocator<U>& o)
            : id(o.id), alloc_count(o.alloc_count), dealloc_count(o.dealloc_count), alloc_log(o.alloc_log) {}

        T* allocate(std::size_t n)
        {
            ++(*alloc_count);
            if(alloc_log)
                alloc_log->push_back(id);
            return static_cast<T*>(::operator new(n * sizeof(T)));
        }

        void deallocate(T* p, std::size_t)
        {
            ++(*dealloc_count);
            ::operator delete(p);
        }
    };

    void
    testAllocatorCapturedOnCreation()
    {
        // Verify that the allocator is captured when the task is created
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        bool completed = false;

        int alloc_count = 0;
        int dealloc_count = 0;
        std::vector<int> alloc_log;

        tracking_frame_allocator<> alloc{1, &alloc_count, &dealloc_count, &alloc_log};

        auto simple = []() -> task<void> {
            co_return;
        };

        run_async(ex, std::stop_token{}, alloc,
            [&]() { completed = true; },
            [](std::exception_ptr) {})(simple());

        BOOST_TEST(completed);
        // At least one allocation should have used our allocator
        BOOST_TEST_GE(alloc_count, 1);
        BOOST_TEST(!alloc_log.empty());
        for(int id : alloc_log)
            BOOST_TEST_EQ(id, 1);
    }

    void
    testAllocatorUsedByChildTasks()
    {
        // Verify that child tasks use the same allocator as the parent
        // Note: HALO may elide child task allocation if directly awaited
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        bool completed = false;

        int alloc_count = 0;
        int dealloc_count = 0;
        std::vector<int> alloc_log;

        tracking_frame_allocator<> alloc{1, &alloc_count, &dealloc_count, &alloc_log};

        auto inner = []() -> task<int> {
            co_return 42;
        };

        auto outer = [inner]() -> task<int> {
            int v = co_await inner();
            co_return v + 1;
        };

        int result = 0;
        run_async(ex, std::stop_token{}, alloc,
            [&](int v) {
                result = v;
                completed = true;
            },
            [](std::exception_ptr) {})(outer());

        BOOST_TEST(completed);
        BOOST_TEST_EQ(result, 43);
        // At least the outer task should be allocated
        BOOST_TEST_GE(alloc_count, 1);
        // All allocations must use our allocator
        for(int id : alloc_log)
            BOOST_TEST_EQ(id, 1);
    }

    void
    testDeeplyNestedAllocatorPropagation()
    {
        // Verify allocator propagates through deep task nesting
        // Note: HALO may elide some allocations, so we just verify
        // that all allocations that DO happen use our allocator
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        bool completed = false;

        int alloc_count = 0;
        int dealloc_count = 0;
        std::vector<int> alloc_log;

        tracking_frame_allocator<> alloc{1, &alloc_count, &dealloc_count, &alloc_log};

        auto level4 = []() -> task<int> {
            co_return 1;
        };

        auto level3 = [level4]() -> task<int> {
            co_return co_await level4() + 10;
        };

        auto level2 = [level3]() -> task<int> {
            co_return co_await level3() + 100;
        };

        auto level1 = [level2]() -> task<int> {
            co_return co_await level2() + 1000;
        };

        int result = 0;
        run_async(ex, std::stop_token{}, alloc,
            [&](int v) {
                result = v;
                completed = true;
            },
            [](std::exception_ptr) {})(level1());

        BOOST_TEST(completed);
        BOOST_TEST_EQ(result, 1111);
        // At least some allocations should occur
        BOOST_TEST_GE(alloc_count, 1);
        // All allocations must use our allocator (HALO may reduce count)
        for(int id : alloc_log)
            BOOST_TEST_EQ(id, 1);
    }

    void
    testDeallocationCount()
    {
        // Verify that all allocations are eventually deallocated
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        bool completed = false;

        int alloc_count = 0;
        int dealloc_count = 0;

        tracking_frame_allocator alloc{1, &alloc_count, &dealloc_count, nullptr};

        auto inner = []() -> task<int> {
            co_return 42;
        };

        auto outer = [inner]() -> task<int> {
            co_return co_await inner();
        };

        run_async(ex, std::stop_token{}, alloc,
            [&](int) { completed = true; },
            [](std::exception_ptr) {})(outer());

        BOOST_TEST(completed);
        // All allocations should be balanced by deallocations
        BOOST_TEST_EQ(alloc_count, dealloc_count);
    }

    void testFrameAllocationOrder()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        bool completed = false;

        int alloc_count = 0;
        int dealloc_count = 0;
        std::vector<int> alloc_log;

        // Allocator ID 1 = launcher (Frame #2)
        // Allocator ID 2 = task (Frame #1)
        tracking_frame_allocator<> alloc{1, &alloc_count, &dealloc_count, &alloc_log};

        auto simple = []() -> task<void> {
            co_return;
        };

        run_async(ex, std::stop_token{}, alloc,
            [&]() { completed = true; },
            [](std::exception_ptr) {})(simple());

        BOOST_TEST(completed);
        BOOST_TEST_GE(alloc_count, 1);
        BOOST_TEST(!alloc_log.empty());

        // Verify all allocations used the same allocator
        for(int id : alloc_log)
            BOOST_TEST_EQ(id, 1);

        // Expected allocation order:
        // 1. Frame #2 (launcher) is allocated first
        // 2. Frame #1 (task) is allocated second
        // Expected deallocation order:
        // 1. Frame #1 (task) is destroyed first
        // 2. Frame #2 (launcher) is destroyed last
        // This guarantees the pointer in Frame #1's wrapper to Frame #2's embedder is always valid
    }

    //------------------------------------------------------
    // get_stop_token() tests
    //------------------------------------------------------

    static task<bool>
    task_checks_stop_token()
    {
        auto token = (co_await this_coro::environment)->stop_token;
        co_return token.stop_requested();
    }

    static task<bool>
    task_checks_stop_possible()
    {
        auto token = (co_await this_coro::environment)->stop_token;
        co_return token.stop_possible();
    }

    void
    testGetStopTokenBasic()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        bool stop_possible = true;

        run_async(ex,
            [&](bool v) { stop_possible = v; },
            [](std::exception_ptr) {})(task_checks_stop_possible());

        BOOST_TEST(!stop_possible);
    }

    void
    testGetStopTokenWithSource()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        std::stop_source source;
        bool stop_requested = true;

        auto outer = []() -> task<bool> {
            auto token = (co_await this_coro::environment)->stop_token;
            co_return token.stop_requested();
        };

        run_async(ex,
            [&](bool v) { stop_requested = v; },
            [](std::exception_ptr) {})(outer());

        BOOST_TEST(!stop_requested);
    }

    static task<std::stop_token>
    inner_task_returns_token()
    {
        co_return (co_await this_coro::environment)->stop_token;
    }

    static task<bool>
    outer_task_propagates_token()
    {
        auto outer_token = (co_await this_coro::environment)->stop_token;
        auto inner_token = co_await inner_task_returns_token();
        co_return outer_token.stop_possible() == inner_token.stop_possible();
    }

    void
    testGetStopTokenPropagation()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        bool tokens_match = false;

        run_async(ex,
            [&](bool v) { tokens_match = v; },
            [](std::exception_ptr) {})(outer_task_propagates_token());

        BOOST_TEST(tokens_match);
    }

    static task<int>
    task_with_cancellation_check()
    {
        auto token = (co_await this_coro::environment)->stop_token;
        int count = 0;

        for (int i = 0; i < 100; ++i)
        {
            if (token.stop_requested())
                co_return count;
            ++count;
        }

        co_return count;
    }

    void
    testGetStopTokenInLoop()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        int result = 0;

        run_async(ex,
            [&](int v) { result = v; },
            [](std::exception_ptr) {})(task_with_cancellation_check());

        BOOST_TEST_EQ(result, 100);
    }

    static task<bool>
    task_get_token_multiple_times()
    {
        auto t1 = (co_await this_coro::environment)->stop_token;
        auto t2 = (co_await this_coro::environment)->stop_token;
        auto t3 = (co_await this_coro::environment)->stop_token;

        co_return t1.stop_possible() == t2.stop_possible() &&
                  t2.stop_possible() == t3.stop_possible();
    }

    void
    testGetStopTokenMultipleCalls()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        bool all_same = false;

        run_async(ex,
            [&](bool v) { all_same = v; },
            [](std::exception_ptr) {})(task_get_token_multiple_times());

        BOOST_TEST(all_same);
    }

    struct tear_down_t
    {
        bool *torn_down;
        tear_down_t(bool &torn_down) : torn_down(&torn_down) {}
        tear_down_t(tear_down_t && rhs) noexcept : torn_down(std::exchange(rhs.torn_down, nullptr)) {}
        ~tear_down_t()
        {
            if (torn_down)
                *torn_down = true;
        }
    };

    void testTearDown()
    {
        bool torn_down = false;


        auto l =[](tear_down_t ) -> capy::task<void> {co_return ;};

        {
            auto t = l(torn_down);
            BOOST_TEST(!torn_down);
        }

        BOOST_TEST(torn_down);
    }

    void testDelete()
    {
        bool td1 = false, td2 = false;
        {
            auto l = []() -> capy::task<void>
                    {
                        co_await self_destroy_awaitable{};
                    };
            int dispatch_count = 0;
            test_executor ex(dispatch_count);

            run_async(ex,
                [t = tear_down_t(td1)] { BOOST_TEST(false); },
                [t = tear_down_t(td2)](std::exception_ptr) {BOOST_TEST(false);})(l());

            BOOST_TEST(dispatch_count == 1); // async_run dispatches once to start the test.
        }
        // CHECK if the handlers got destroyed - since we're doing a hard shutdown here, it's ok if they were to live on in the executor.
        BOOST_TEST(td1 == true);
        BOOST_TEST(td2 == true);
    }

    // Destroying a coroutine that a parent awaits destroys the parent
    // too, and the parent's task must not destroy it a second time.
    void testDestroyAwaitedChild()
    {
        int child_down = 0, parent_down = 0, handler_down = 0;
        {
            auto child = [](destroy_count_t) -> capy::task<void>
            {
                co_await self_destroy_awaitable{};
            };
            auto parent = [&](destroy_count_t) -> capy::task<void>
            {
                co_await child(destroy_count_t(child_down));
            };
            int dispatch_count = 0;
            test_executor ex(dispatch_count);
            run_async(ex,
                [t = destroy_count_t(handler_down)] { BOOST_TEST(false); },
                [](std::exception_ptr) { BOOST_TEST(false); })(
                parent(destroy_count_t(parent_down)));
        }
        BOOST_TEST_EQ(child_down, 1);
        BOOST_TEST_EQ(parent_down, 1);
        BOOST_TEST_EQ(handler_down, 1);
    }

    // The trampoline of run_async(ex, alloc) holds the allocator that
    // frames below it deallocate through, so teardown from below must
    // free each frame before destroying its parent.
    void testTeardownFreesChildBeforeAllocatorOwner()
    {
        alloc_counts st;
        int child_down = 0, parent_down = 0;
        parked slot;
        auto child = [](parked* s, destroy_count_t) -> task<void>
        {
            co_await park_awaitable{s};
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
        BOOST_TEST_EQ(child_down, 1);
        BOOST_TEST_EQ(parent_down, 1);
        BOOST_TEST(st.allocs > 0);
        BOOST_TEST(st.balanced());
    }

    // Every frame of a torn-down chain is freed before the frame that
    // owns the chain's memory resource is destroyed.
    void testTeardownFreesFramesBeforeResourceOwner()
    {
        lease_resource mr;
        int leaf_down = 0, mid_down = 0, owner_down = 0;
        parked slot;
        std::queue<coro_chain> q;
        queuing_executor ex(q);
        auto leaf = [](parked* s, destroy_count_t)
            -> task<void>
        {
            co_await park_awaitable{s};
        };
        auto mid = [&](destroy_count_t) -> task<void>
        {
            co_await leaf(&slot, destroy_count_t(leaf_down));
        };
        auto owner = [&](destroy_count_t) -> task<void>
        {
            lease l(mr);
            co_await capy::run(&mr)(mid(destroy_count_t(mid_down)));
        };
        run_async(ex)(owner(destroy_count_t(owner_down)));
        pump(q);
        BOOST_TEST(slot);

        slot.reset();
        pump(q);
        BOOST_TEST_EQ(leaf_down, 1);
        BOOST_TEST_EQ(mid_down, 1);
        BOOST_TEST_EQ(owner_down, 1);
        BOOST_TEST(mr.allocs.load() > 0);
        BOOST_TEST(mr.balanced());
    }

    // Every frame of a torn-down chain is freed before run_async's
    // handlers are destroyed with the launch that owns the resource;
    // only that launch's own frame is freed after them.
    void testTeardownFreesFramesBeforeLaunch()
    {
        lease_resource mr;
        int leaf_down = 0, root_down = 0;
        parked slot;
        std::queue<coro_chain> q;
        queuing_executor ex(q);
        auto leaf = [](parked* s, destroy_count_t)
            -> task<void>
        {
            co_await park_awaitable{s};
        };
        auto root = [&](destroy_count_t) -> task<void>
        {
            co_await leaf(&slot, destroy_count_t(leaf_down));
        };
        run_async(ex, &mr,
            [l = lease(mr)] { BOOST_TEST(false); },
            [](std::exception_ptr) { BOOST_TEST(false); })(
            root(destroy_count_t(root_down)));
        pump(q);
        BOOST_TEST(slot);

        slot.reset();
        pump(q);
        BOOST_TEST_EQ(leaf_down, 1);
        BOOST_TEST_EQ(root_down, 1);
        BOOST_TEST(mr.allocs.load() > 1);
        BOOST_TEST_EQ(mr.allocs.load(), mr.deallocs.load());
        BOOST_TEST_EQ(mr.late.load(), 1);
    }

    // A chain comes down innermost first: each frame's locals, then its
    // parameters, before the frame that awaited it, and the completion
    // handlers last.
    void testTeardownDestroysInnermostFirst()
    {
        std::vector<std::string> log;
        struct note
        {
            std::vector<std::string>* log;
            char const* what;

            note(std::vector<std::string>& l, char const* w) noexcept
                : log(&l)
                , what(w)
            {
            }

            note(note&& o) noexcept
                : log(std::exchange(o.log, nullptr))
                , what(o.what)
            {
            }

            ~note()
            {
                if(log)
                    log->push_back(what);
            }
        };
        parked slot;
        {
            auto leaf = [&](note) -> task<void>
            {
                note local(log, "leaf local");
                co_await park_awaitable{&slot};
            };
            auto mid = [&](note) -> task<void>
            {
                note local(log, "mid local");
                co_await leaf(note(log, "leaf param"));
            };
            auto root = [&](note) -> task<void>
            {
                note local(log, "root local");
                co_await mid(note(log, "mid param"));
            };
            std::queue<coro_chain> q;
            queuing_executor ex(q);
            run_async(ex,
                [n = note(log, "handler")] { BOOST_TEST(false); },
                [](std::exception_ptr) { BOOST_TEST(false); })(
                root(note(log, "root param")));
            pump(q);
            BOOST_TEST(slot);

            slot.reset();
            pump(q);
        }
        std::vector<std::string> const expected{
            "leaf local", "leaf param", "mid local", "mid param",
            "root local", "root param", "handler"};
        BOOST_TEST(log == expected);
    }

    // A long chain is torn down once, every frame freed.
    void testLongChainTeardown()
    {
        constexpr int depth = 100;
        alloc_counts st;
        int down = 0;
        parked slot;
        {
            std::queue<coro_chain> q;
            queuing_executor ex(q);
            run_async(ex, counting_allocator<std::byte>(st))(
                nest_chain(depth, &slot, &down, destroy_count_t(down)));
            pump(q);
            BOOST_TEST(slot);
            BOOST_TEST_EQ(down, 0);

            slot.reset();
            pump(q);
        }
        BOOST_TEST_EQ(down, depth + 1);
        BOOST_TEST(st.balanced());
    }

    // A by-value parameter that owns another frame is destroyed after
    // the promise but before the frame is freed; freeing that frame must
    // not destroy the parents of the frame still being torn down.
    void testTeardownWithFrameOwningParameter()
    {
        alloc_counts st;
        int sub_down = 0, parent_down = 0;
        parked slot;
        auto sub = [](destroy_count_t) -> task<void>
        {
            co_return;
        };
        auto leaf = [](task<void> t, parked* s)
            -> task<void>
        {
            std::ignore = t;
            co_await park_awaitable{s};
        };
        auto parent = [&](parked* s, destroy_count_t)
            -> task<void>
        {
            co_await leaf(sub(destroy_count_t(sub_down)), s);
        };
        int n = 0;
        test_executor ex(n);
        run_async(ex, counting_allocator<std::byte>(st))(
            parent(&slot, destroy_count_t(parent_down)));
        BOOST_TEST(slot);
        slot.reset();
        BOOST_TEST_EQ(sub_down, 1);
        BOOST_TEST_EQ(parent_down, 1);
        BOOST_TEST(st.allocs > 0);
        BOOST_TEST(st.balanced());
    }

    // Through run(), the parent may belong to another context, so its
    // destruction is posted to its own executor instead of done inline.
    void testDestroyAwaitedChildThroughRun()
    {
        int child_down = 0, parent_down = 0;
        std::queue<coro_chain> q;
        {
            int dispatch_count = 0;
            test_executor ex(dispatch_count);
            queuing_executor caller(q);
            auto child = [](destroy_count_t) -> capy::task<void>
            {
                co_await self_destroy_awaitable{};
            };
            auto parent = [&](destroy_count_t) -> capy::task<void>
            {
                co_await capy::run(ex)(child(destroy_count_t(child_down)));
            };
            run_async(caller)(parent(destroy_count_t(parent_down)));
            BOOST_TEST_EQ(q.size(), 1u);
            auto start = std::move(q.front());
            q.pop();
            start.resume();
            BOOST_TEST_EQ(child_down, 1);
            BOOST_TEST_EQ(parent_down, 0);
            BOOST_TEST(!q.empty());
            pump(q);
        }
        BOOST_TEST_EQ(child_down, 1);
        BOOST_TEST_EQ(parent_down, 1);
    }

    void testStop()
    {

        std::atomic<int> state = 0;
        std::binary_semaphore suspended{0};

        auto l = [&]() -> capy::task<void>
        {
            struct scope_check
            {
                std::atomic<int> &state;
                ~scope_check() { BOOST_TEST(state == 2);}
            } sc{state};

            state = 1;
            suspended.release();
            co_await stop_only_awaitable{};
            state = 2;
        };


        {
            std::jthread jt(
                [&](std::stop_token st)
                {
                    int dispatch_count = 0;
                    test_executor ex(dispatch_count);
                    run_async(ex, st)(l());
                }
            );
            suspended.acquire();
            BOOST_TEST(state == 1);
        }

        BOOST_TEST(state == 2);
    }

    // A ContextAwaitable whose await_suspend returns bool, to drive the
    // non-handle branch of the task's awaiter.
    struct bool_resume_awaitable
    {
        bool await_ready() const noexcept { return false; }
        bool await_suspend(std::coroutine_handle<>, await_context const*) noexcept
        {
            return false;  // do not suspend
        }
        int await_resume() noexcept { return 7; }
    };

    // Not ready, and await_suspend returns void: the coroutine stays
    // suspended until the test resumes it. Where the symmetric-transfer
    // workaround is on, this is the void branch of
    // detail::await_ready_then_suspend.
    struct void_suspend_awaitable
    {
        std::coroutine_handle<>& slot;

        bool await_ready() const noexcept { return false; }

        void await_suspend(
            std::coroutine_handle<> h, await_context const*) noexcept
        {
            slot = h;
        }

        int await_resume() const noexcept { return 7; }
    };

    static task<int>
    void_suspend_session(std::coroutine_handle<>& slot)
    {
        co_return co_await void_suspend_awaitable{slot};
    }

    void
    testVoidSuspendAwaitable()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);

        std::coroutine_handle<> parked;
        int result = 0;

        run_async(ex, [&](int v) { result = v; })(
            void_suspend_session(parked));

        BOOST_TEST(static_cast<bool>(parked));
        BOOST_TEST_EQ(result, 0);
        if(parked)
            parked.resume();
        BOOST_TEST_EQ(result, 7);
    }

    void
    testBoolSuspendAwaitable()
    {
        auto coro = []() -> task<int> {
            co_return co_await bool_resume_awaitable{};
        };
        int result = 0;
        test::run_blocking([&](int v) { result = v; })(coro());
        BOOST_TEST_EQ(result, 7);
    }

    // Suspends by parking the handle and returning noop_coroutine, so
    // the coroutine resumes later from whatever stack calls resume(),
    // rather than being transferred into inline. This is the shape of
    // an async read that completes on the io_context thread.
    struct parking_awaitable
    {
        std::coroutine_handle<>& slot;

        bool await_ready() const noexcept { return false; }

        std::coroutine_handle<>
        await_suspend(
            std::coroutine_handle<> h, await_context const*) const noexcept
        {
            slot = h;
            return std::noop_coroutine();
        }

        // Returning a value the body tests before throwing mirrors
        // `auto [ec, n] = co_await sock.read_some(buf); if(ec) throw;`.
        bool await_resume() const noexcept { return true; }
    };

    // The body whose catch must run. Kept as a coroutine taking
    // references rather than a capturing lambda so the shape matches
    // the corosio session function this reproduces.
    static task<void>
    deferred_throw_session(
        std::coroutine_handle<>& slot,
        bool& caught)
    {
        try
        {
            if(co_await parking_awaitable{slot})
                throw_test_exception("deferred resume");
        }
        catch(test_exception const&)
        {
            caught = true;
        }
    }

    // Regression test for an MSVC 14.51 ARM64 release codegen bug.
    //
    // When a co_await whose await_suspend returns a coroutine_handle
    // suspends, and the coroutine is later resumed from a different
    // call stack, a throw in the same try block was not caught by the
    // catch beside it. The exception escaped to the promise's
    // unhandled_exception and reached run_async's error handler; in
    // corosio's 3a_echo_server documentation test it terminated the
    // process.
    //
    // detail::symmetric_transfer hides the bug wherever its workaround
    // is enabled, because it resumes on the current stack and returns
    // void instead of performing a real symmetric transfer. So this
    // test passes on every compiler the workaround covers, and is only
    // meaningful where it does not.
    //
    // The escape is checked through run_async's error handler rather
    // than allowed to propagate: an uncaught exception here would
    // terminate the whole test binary and hide every other result.
    void
    testCatchAfterDeferredResume()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);

        std::coroutine_handle<> parked;
        bool caught = false;
        bool escaped = false;
        bool completed = false;

        run_async(ex,
            [&]() { completed = true; },
            [&](std::exception_ptr) { escaped = true; })(
                deferred_throw_session(parked, caught));

        // The awaitable parked the handle and nothing has thrown yet.
        BOOST_TEST(static_cast<bool>(parked));
        BOOST_TEST(!caught);

        // Resume from here, not from inside await_suspend: arriving on
        // an unrelated call stack is what the bug needs.
        parked.resume();

        BOOST_TEST(caught);
        BOOST_TEST(!escaped);
        BOOST_TEST(completed);
    }

    // An opaque call placed before the try in the two tests below.
    // The MSVC ARM64 defect they cover needs a call there.
    static BOOST_CAPY_NOINLINE void
    call_before_try(bool& marker)
    {
        marker = true;
    }

    // Parks like parking_awaitable, but its await_ready performs an
    // atomic read-modify-write that never succeeds here, as
    // async_waker's does to consume a latched wakeup. await_resume
    // throws.
    struct rmw_ready_awaitable
    {
        std::coroutine_handle<>& slot;
        std::atomic<int>& state;

        bool await_ready() noexcept
        {
            int expected = 1;
            return state.compare_exchange_strong(
                expected, 0,
                std::memory_order_acq_rel,
                std::memory_order_acquire);
        }

        std::coroutine_handle<>
        await_suspend(
            std::coroutine_handle<> h, await_context const*) noexcept
        {
            slot = h;
            return std::noop_coroutine();
        }

        void await_resume() const
        {
            throw_test_exception("rmw ready");
        }
    };

    static task<void>
    rmw_ready_session(
        std::coroutine_handle<>& slot,
        std::atomic<int>& state,
        bool& marker,
        bool& caught)
    {
        call_before_try(marker);
        try
        {
            co_await rmw_ready_awaitable{slot, state};
        }
        catch(test_exception const&)
        {
            caught = true;
        }
    }

    // Regression test for a second MSVC 14.51 ARM64 release defect,
    // which the void-returning symmetric_transfer does not cover.
    //
    // With a call before the try, and an awaiter whose await_ready
    // performs an atomic read-modify-write, the throw from
    // await_resume was not caught by the catch beside it. It
    // escaped to run_async's error handler. A plain or atomic load
    // in await_ready did not trigger it. The task's awaiter avoids it
    // by asking the wrapped await_ready from inside await_suspend
    // (detail::await_ready_then_suspend).
    //
    // As with testCatchAfterDeferredResume, the escape is checked
    // through the error handler so it cannot terminate the binary.
    void
    testCatchAfterRmwAwaitReady()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);

        std::coroutine_handle<> parked;
        std::atomic<int> state{0};
        bool marker = false;
        bool caught = false;
        bool escaped = false;
        bool completed = false;

        run_async(ex,
            [&]() { completed = true; },
            [&](std::exception_ptr) { escaped = true; })(
                rmw_ready_session(parked, state, marker, caught));

        BOOST_TEST(static_cast<bool>(parked));
        BOOST_TEST(marker);
        if(parked)
            parked.resume();

        BOOST_TEST(caught);
        BOOST_TEST(!escaped);
        BOOST_TEST(completed);
    }

    static task<void>
    waker_session(
        async_waker& w,
        bool& marker,
        bool& caught)
    {
        call_before_try(marker);
        try
        {
            auto [ec] = co_await w.wait();
            (void)ec;
            throw_test_exception("woken");
        }
        catch(test_exception const&)
        {
            caught = true;
        }
    }

    // The same defect through async_waker, the shape that first
    // exposed it: a call before the try, then a wait. On MSVC 14.51
    // ARM64 release the throw after a successful wait escaped the
    // catch. test_executor posts inline, so wake() resumes the
    // session on this stack.
    void
    testCatchAroundWakerWait()
    {
        int dispatch_count = 0;
        test_executor ex(dispatch_count);

        async_waker w;
        bool marker = false;
        bool caught = false;
        bool escaped = false;
        bool completed = false;

        run_async(ex,
            [&]() { completed = true; },
            [&](std::exception_ptr) { escaped = true; })(
                waker_session(w, marker, caught));

        BOOST_TEST(marker);
        BOOST_TEST(!caught);
        w.wake();

        BOOST_TEST(caught);
        BOOST_TEST(!escaped);
        BOOST_TEST(completed);
    }

    void
    testMoveAssignFromOwnedTask()
    {
        struct holder
        {
            std::unique_ptr<task<int>> inner;
        };

        auto make_inner = []() -> task<int> { co_return 42; };
        auto make_outer = [](holder) -> task<int> { co_return 1; };

        auto inner_ptr = std::make_unique<task<int>>(make_inner());
        task<int>* raw_inner = inner_ptr.get();
        task<int> t = make_outer(holder{std::move(inner_ptr)});

        // t's frame owns *raw_inner; operator= must steal raw_inner's
        // handle before destroying t's old frame.
        t = std::move(*raw_inner);
        BOOST_TEST(t.handle() != nullptr);

        int result = 0;
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        run_async(ex, [&](int v) { result = v; })(std::move(t));
        BOOST_TEST_EQ(result, 42);
    }

    void
    testReturnMoveConstructibleNonAssignable()
    {
        struct record
        {
            int const id;
            record(int i) noexcept : id(i) {}
            record(record&&) = default;
            record& operator=(record&&) = delete;
        };

        static_assert(noexcept(std::declval<task<>&>().await_suspend(
            std::coroutine_handle<>{}, nullptr)));

        auto make_rec = []() -> task<record> { co_return record{99}; };
        int got = 0;
        int dispatch_count = 0;
        test_executor ex(dispatch_count);
        run_async(ex, [&](record r) { got = r.id; })(make_rec());
        BOOST_TEST_EQ(got, 99);
    }

    void
    run()
    {
        testMoveAssignDestroysHeldFrame();
        testMoveAssignFromOwnedTask();
        testReturnMoveConstructibleNonAssignable();
#if !defined(_WIN32)
        testDestroyLentTaskTerminates();
        testMoveAssignOverLentTaskTerminates();
        testDestroyUnstartedOrFinishedTaskIsFine();
#endif
        testCatchAfterDeferredResume();
        testCatchAfterRmwAwaitReady();
        testCatchAroundWakerWait();
        testBoolSuspendAwaitable();
        testVoidSuspendAwaitable();
        testReturnValue();
        testException();
        testTaskAwaitsTask();
        testDestroyedTaskWithException();
        testExceptionReplacedInCatch();
        testExceptionWithCancellation();
        testMoveOperations();
        testAwaitReady();

        // task<void> tests
        testVoidTaskBasic();
        testVoidTaskException();
        testVoidTaskAwaits();
        testVoidTaskChain();
        testVoidTaskMove();

        // affinity preservation tests
        testNoDispatcherRunsInline();
        testFinalSuspendUsesDispatcher();

        // run_async() function tests
        testAsyncRunValueTask();
        testAsyncRunVoidTask();
        testAsyncRunTaskWithException();
        testAsyncRunVoidTaskWithException();
        testAsyncRunWithNestedAwaits();
        testAsyncRunChained();
        testAsyncRunErrorHandler();
        testAsyncRunFireAndForget();
        testAsyncRunSingleHandler();

        // get_stop_token() tests
        testGetStopTokenBasic();
        testGetStopTokenWithSource();
        testGetStopTokenPropagation();
        testGetStopTokenInLoop();
        testGetStopTokenMultipleCalls();

        testTearDown();
        testDelete();
        testDestroyAwaitedChild();
        testDestroyAwaitedChildThroughRun();
        testTeardownFreesChildBeforeAllocatorOwner();
        testTeardownFreesFramesBeforeResourceOwner();
        testTeardownFreesFramesBeforeLaunch();
        testTeardownDestroysInnermostFirst();
        testLongChainTeardown();
        testTeardownWithFrameOwningParameter();
        testStop();
    }
};

TEST_SUITE(
    task_test,
    "boost.capy.task");

} // capy
} // boost
