//
// Copyright (c) 2025 Ruben Perez Hidalgo (rubenperez038 at gmail dot com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/ex/async_condition.hpp>

#include <boost/capy/concept/context_awaitable.hpp>
#include <boost/capy/error.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/ex/executor_ref.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/strand.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>

#include <cstddef>
#include <memory>
#include <queue>
#include <stop_token>
#include <system_error>
#include <type_traits>
#include <vector>

#include "test_helpers.hpp"

namespace boost {
namespace capy {

static_assert(ContextAwaitable<async_condition::wait_awaiter>);

// Waiters link into the condition variable's lists by address, so
// neither it nor a waiter may be copied or assigned; an unsuspended
// waiter moves.
static_assert(!std::is_copy_constructible_v<async_condition>);
static_assert(!std::is_move_constructible_v<async_condition>);
static_assert(!std::is_copy_assignable_v<async_condition>);
static_assert(!std::is_move_assignable_v<async_condition>);
static_assert(std::is_nothrow_move_constructible_v<
    async_condition::wait_awaiter>);
static_assert(!std::is_copy_constructible_v<
    async_condition::wait_awaiter>);
static_assert(!std::is_copy_assignable_v<
    async_condition::wait_awaiter>);
static_assert(!std::is_move_assignable_v<
    async_condition::wait_awaiter>);

struct async_condition_test
{
    // A waiter that records the code it completes with and the order
    // in which it did so.
    struct record
    {
        bool done = false;
        std::error_code ec;
    };

    static task<void>
    waiter(async_condition& cv, record& r)
    {
        auto [ec] = co_await cv.wait();
        r.ec = ec;
        r.done = true;
    }

    static task<void>
    ordered_waiter(
        async_condition& cv,
        std::vector<int>& order,
        int id)
    {
        std::ignore = co_await cv.wait();
        order.push_back(id);
    }

    //------------------------------------------------------------

    // A condition variable keeps no state, so a wait always suspends.
    void
    testAwaitReadyAlwaysFalse()
    {
        async_condition cv;
        BOOST_TEST(!cv.wait().await_ready());
        cv.notify_one();
        BOOST_TEST(!cv.wait().await_ready());
        cv.notify_all();
        BOOST_TEST(!cv.wait().await_ready());
    }

    // Notifications delivered with nobody waiting are discarded, not
    // remembered: a waiter arriving afterwards still suspends.
    void
    testNotifyWithNoWaiters()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        async_condition cv;

        cv.notify_one();
        cv.notify_all();
        BOOST_TEST(q.empty());

        record r;
        run_async(ex)(waiter(cv, r));
        pump(q);
        BOOST_TEST(!r.done);

        cv.notify_one();
        pump(q);
        BOOST_TEST(r.done);
        BOOST_TEST(!r.ec);
    }

    // notify_one resumes the longest-waiting coroutine and leaves the
    // others queued.
    void
    testNotifyOneWakesOldest()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        async_condition cv;
        record r1, r2, r3;

        run_async(ex)(waiter(cv, r1));
        run_async(ex)(waiter(cv, r2));
        run_async(ex)(waiter(cv, r3));
        pump(q);
        BOOST_TEST(!r1.done);

        cv.notify_one();
        pump(q);
        BOOST_TEST(r1.done);
        BOOST_TEST(!r1.ec);
        BOOST_TEST(!r2.done);
        BOOST_TEST(!r3.done);

        cv.notify_one();
        pump(q);
        BOOST_TEST(r2.done);
        BOOST_TEST(!r3.done);

        cv.notify_one();
        pump(q);
        BOOST_TEST(r3.done);
    }

    // notify_all resumes every waiter queued at the moment of the call,
    // in arrival order.
    void
    testNotifyAllWakesEveryone()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        async_condition cv;
        std::vector<int> order;

        run_async(ex)(ordered_waiter(cv, order, 1));
        run_async(ex)(ordered_waiter(cv, order, 2));
        run_async(ex)(ordered_waiter(cv, order, 3));
        pump(q);
        BOOST_TEST(order.empty());

        cv.notify_all();
        pump(q);

        BOOST_TEST_EQ(order.size(), 3u);
        if(order.size() == 3u)
        {
            BOOST_TEST_EQ(order[0], 1);
            BOOST_TEST_EQ(order[1], 2);
            BOOST_TEST_EQ(order[2], 3);
        }

        // Nothing is remembered: a further notify_all finds an empty
        // queue and does nothing.
        cv.notify_all();
        pump(q);
        BOOST_TEST_EQ(order.size(), 3u);
    }

    // A coroutine that waits again from its own resumption is not woken
    // a second time by the notify_all that resumed it, because the whole
    // queue is claimed before anything is posted.
    void
    testNotifyAllDoesNotWakeReWaiter()
    {
        int dispatch_count = 0;
        async_condition cv;
        int rounds = 0;

        auto looper = [](async_condition& c, int& n) -> task<void>
        {
            for(int i = 0; i < 2; ++i)
            {
                auto [ec] = co_await c.wait();
                BOOST_TEST(!ec);
                ++n;
            }
        };

        // An inline executor resumes the waiter from inside notify_all,
        // so the re-wait happens while that call is still running.
        run_async(test_executor(dispatch_count))(looper(cv, rounds));
        BOOST_TEST_EQ(rounds, 0);

        cv.notify_all();
        BOOST_TEST_EQ(rounds, 1);

        cv.notify_all();
        BOOST_TEST_EQ(rounds, 2);
    }

    // The same, for notify_one.
    void
    testNotifyOneWithInlineExecutor()
    {
        int dispatch_count = 0;
        async_condition cv;
        record r1, r2;

        run_async(test_executor(dispatch_count))(waiter(cv, r1));
        run_async(test_executor(dispatch_count))(waiter(cv, r2));
        BOOST_TEST(!r1.done);

        cv.notify_one();
        BOOST_TEST(r1.done);
        BOOST_TEST(!r1.ec);
        BOOST_TEST(!r2.done);

        cv.notify_one();
        BOOST_TEST(r2.done);
        BOOST_TEST(!r2.ec);
    }

    //------------------------------------------------------------

    // A stop request while suspended completes the wait with
    // error::canceled and takes the waiter out of the queue.
    void
    testCancellation()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        std::stop_source ss;
        async_condition cv;
        record r;

        run_async(ex, ss.get_token())(waiter(cv, r));
        pump(q);
        BOOST_TEST(!r.done);

        ss.request_stop();
        pump(q);
        BOOST_TEST(r.done);
        BOOST_TEST(r.ec == make_error_code(error::canceled));

        // The canceled waiter is gone, so a notification finds nobody.
        cv.notify_one();
        BOOST_TEST(q.empty());
    }

    // A stop request already pending when the wait starts cancels it
    // without ever enqueuing the waiter.
    void
    testPreSignaledToken()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        std::stop_source ss;
        ss.request_stop();
        async_condition cv;
        record r;

        run_async(ex, ss.get_token())(waiter(cv, r));
        pump(q);
        BOOST_TEST(r.done);
        BOOST_TEST(r.ec == make_error_code(error::canceled));

        cv.notify_all();
        BOOST_TEST(q.empty());
    }

    // notify_one skips a waiter a stop callback already claimed and
    // wakes the next eligible one, so a cancellation racing a
    // notification cannot swallow it.
    void
    testNotifyOneSkipsCanceledWaiter()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        std::stop_source ss;
        async_condition cv;
        record r1, r2;

        run_async(ex, ss.get_token())(waiter(cv, r1));
        run_async(ex)(waiter(cv, r2));
        pump(q);

        // The stop callback claims r1 and posts it, but leaves it
        // linked in the wait queue until it resumes.
        ss.request_stop();
        BOOST_TEST_EQ(q.size(), 1u);
        BOOST_TEST(!r1.done);

        // notify_one must step over the claimed waiter.
        cv.notify_one();
        pump(q);

        BOOST_TEST(r1.done);
        BOOST_TEST(r1.ec == make_error_code(error::canceled));
        BOOST_TEST(r2.done);
        BOOST_TEST(!r2.ec);
    }

    // notify_all likewise skips a waiter already claimed by a stop
    // callback.
    void
    testNotifyAllSkipsCanceledWaiter()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        std::stop_source ss;
        async_condition cv;
        record r1, r2;

        run_async(ex, ss.get_token())(waiter(cv, r1));
        run_async(ex)(waiter(cv, r2));
        pump(q);

        ss.request_stop();
        cv.notify_all();
        pump(q);

        BOOST_TEST(r1.ec == make_error_code(error::canceled));
        BOOST_TEST(r2.done);
        BOOST_TEST(!r2.ec);
    }

    // A notification that claims the waiter first wins the race; the
    // losing stop callback does nothing and the waiter resumes
    // successfully exactly once.
    void
    testNotifyThenCancelNoDoubleResume()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        std::stop_source ss;
        async_condition cv;
        record r;

        run_async(ex, ss.get_token())(waiter(cv, r));
        pump(q);

        cv.notify_one();
        ss.request_stop();
        BOOST_TEST_EQ(q.size(), 1u);

        pump(q);
        BOOST_TEST(r.done);
        BOOST_TEST(!r.ec);
    }

    // Cancellation reaches a waiter even when its executor runs the
    // post inline.
    void
    testCancellationWithInlineExecutor()
    {
        int dispatch_count = 0;
        std::stop_source ss;
        async_condition cv;
        record r;

        run_async(test_executor(dispatch_count), ss.get_token())(
            waiter(cv, r));
        BOOST_TEST(!r.done);

        ss.request_stop();
        BOOST_TEST(r.done);
        BOOST_TEST(r.ec == make_error_code(error::canceled));
    }

    //------------------------------------------------------------

    // A waiter whose frame is torn down while suspended unlinks itself,
    // so a later notification finds nobody and touches nothing.
    void
    testDestroyWhileSuspended()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        async_condition cv;
        int down = 0;

        auto t = [](async_condition& c, destroy_count_t) -> task<void>
        {
            std::ignore = co_await c.wait();
        };

        run_async(ex)(t(cv, destroy_count_t(down)));
        pump(q);
        BOOST_TEST_EQ(down, 0);

        // Abandon the suspended chain, as a context teardown would.
        cv.notify_one();
        auto c = std::move(q.front());
        q.pop();
        c.reset();
        pump(q);
        BOOST_TEST_EQ(down, 1);

        // The condition variable no longer refers to the waiter.
        cv.notify_one();
        cv.notify_all();
        BOOST_TEST(q.empty());
    }

    // A frame torn down directly by its holder, while the waiter still
    // owns the segment's chain, must disarm that chain: letting
    // ~coro_chain abandon it would post a chain whose root is the frame
    // being destroyed.
    void
    testDestroyHandleWhileSuspended()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        async_condition cv;

        auto t = [](async_condition& c) -> task<void>
        {
            std::ignore = co_await c.wait();
        }(cv);

        auto h = t.handle();
        t.release();
        chain_state st;
        await_context env;
        env.executor = executor_ref(ex);
        env.chain = &st;
        st.bind(h, env.executor);
        h.promise().set_environment(&env);

        h.resume();
        BOOST_TEST(q.empty());

        h.destroy();
        BOOST_TEST(q.empty());

        // The condition variable no longer refers to the waiter.
        cv.notify_one();
        cv.notify_all();
        BOOST_TEST(q.empty());
    }

    // A destroyed condition variable can no longer be notified, so its
    // waiters resume with an error instead of disappearing.
    void
    testDestroyCancelsWaiters()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        auto cv = std::make_unique<async_condition>();
        record r1, r2;
        int down = 0;

        auto counted = [](async_condition& c, record& r,
            destroy_count_t) -> task<void>
        {
            auto [ec] = co_await c.wait();
            r.ec = ec;
            r.done = true;
        };

        run_async(ex)(counted(*cv, r1, destroy_count_t(down)));
        run_async(ex)(counted(*cv, r2, destroy_count_t(down)));
        pump(q);
        BOOST_TEST_EQ(down, 0);

        cv.reset();
        BOOST_TEST_EQ(q.size(), 2u);
        pump(q);

        BOOST_TEST(r1.ec == make_error_code(error::canceled));
        BOOST_TEST(r2.ec == make_error_code(error::canceled));
        BOOST_TEST_EQ(down, 2);
    }

    // A waiter already claimed by notify_one keeps its notification
    // when the condition variable is destroyed; it only loses the
    // ability to forward it, since there is nothing left to forward to.
    void
    testNotifiedWaiterOutlivesCondition()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        auto cv = std::make_unique<async_condition>();
        record r1, r2;

        run_async(ex)(waiter(*cv, r1));
        run_async(ex)(waiter(*cv, r2));
        pump(q);

        cv->notify_one();   // claims r1, parks it in notified_
        cv.reset();         // cancels r2, clears r1's back pointer
        pump(q);

        BOOST_TEST(r1.done);
        BOOST_TEST(!r1.ec);
        BOOST_TEST(r2.done);
        BOOST_TEST(r2.ec == make_error_code(error::canceled));
    }

    // The same, for a waiter claimed by notify_one and then abandoned:
    // its destructor must not forward into a destroyed condition
    // variable.
    void
    testNotifiedWaiterAbandonedAfterCondition()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        auto cv = std::make_unique<async_condition>();
        int down = 0;

        auto t = [](async_condition& c, destroy_count_t) -> task<void>
        {
            std::ignore = co_await c.wait();
        };

        run_async(ex)(t(*cv, destroy_count_t(down)));
        pump(q);

        cv->notify_one();
        cv.reset();
        BOOST_TEST_EQ(q.size(), 1u);

        auto c = std::move(q.front());
        q.pop();
        c.reset();
        pump(q);
        BOOST_TEST_EQ(down, 1);
    }

    // A waiter claimed by its stop request belongs to the executor's
    // queue: discarding it after the condition variable is gone touches
    // nothing.
    void
    testStopClaimedWaiterOutlivesCondition()
    {
        std::queue<work_item> q;
        std::stop_source ss;
        auto cv = std::make_unique<async_condition>();
        int down = 0;

        auto t = [](async_condition& c, destroy_count_t) -> task<void>
        {
            std::ignore = co_await c.wait();
        };

        run_async(queuing_executor(q), ss.get_token())(
            t(*cv, destroy_count_t(down)));
        pump(q);

        ss.request_stop();
        BOOST_TEST_EQ(q.size(), 1u);
        cv.reset();
        q.front().reset();
        q.pop();
        pump(q);
        BOOST_TEST_EQ(down, 1);
    }

    //------------------------------------------------------------

    // A waiter claimed by notify_one but destroyed before it resumes
    // re-issues notify_one, so the wakeup reaches the next waiter
    // instead of being lost.
    void
    testAbandonedWaiterForwardsNotifyOne()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        async_condition cv;
        record r2;
        int down = 0;

        auto gone = [](async_condition& c, destroy_count_t) -> task<void>
        {
            std::ignore = co_await c.wait();
        };

        run_async(ex)(gone(cv, destroy_count_t(down)));
        run_async(ex)(waiter(cv, r2));
        pump(q);

        cv.notify_one();
        BOOST_TEST_EQ(q.size(), 1u);

        // Tear the notified waiter down instead of resuming it.
        auto c = std::move(q.front());
        q.pop();
        c.reset();
        pump(q);

        BOOST_TEST_EQ(down, 1);
        BOOST_TEST(r2.done);
        BOOST_TEST(!r2.ec);
    }

    // Forwarding walks past a waiter a stop callback already claimed.
    void
    testForwardedNotifySkipsCanceledWaiter()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        std::stop_source ss;
        async_condition cv;
        record r2, r3;
        int down = 0;

        auto gone = [](async_condition& c, destroy_count_t) -> task<void>
        {
            std::ignore = co_await c.wait();
        };

        run_async(ex)(gone(cv, destroy_count_t(down)));
        run_async(ex, ss.get_token())(waiter(cv, r2));
        run_async(ex)(waiter(cv, r3));
        pump(q);

        cv.notify_one();        // claims the first waiter
        ss.request_stop();      // claims the second
        BOOST_TEST_EQ(q.size(), 2u);

        auto c = std::move(q.front());
        q.pop();
        c.reset();              // abandon the notified waiter
        pump(q);

        BOOST_TEST_EQ(down, 1);
        BOOST_TEST(r2.ec == make_error_code(error::canceled));
        BOOST_TEST(r3.done);
        BOOST_TEST(!r3.ec);
    }

    // A broadcast is never forwarded: every waiter queued when
    // notify_all ran was already woken, so a waiter destroyed before it
    // resumes owes nothing to a waiter that arrived later.
    void
    testAbandonedWaiterDoesNotForwardNotifyAll()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        // The latecomer runs on its own queue so that it can be made to
        // suspend after notify_all has claimed the other two, while
        // those two are still waiting in `q` to resume.
        std::queue<work_item> q2;
        queuing_executor ex2(q2);
        async_condition cv;
        record r2, r3;
        int down = 0;

        auto gone = [](async_condition& c, destroy_count_t) -> task<void>
        {
            std::ignore = co_await c.wait();
        };

        run_async(ex)(gone(cv, destroy_count_t(down)));
        run_async(ex)(waiter(cv, r2));
        pump(q);

        cv.notify_all();
        BOOST_TEST_EQ(q.size(), 2u);

        // A third waiter joins the now-empty queue, before either
        // notified waiter has resumed.
        run_async(ex2)(waiter(cv, r3));
        pump(q2);
        BOOST_TEST(!r3.done);

        // Abandon the first of the two notified waiters.
        auto c = std::move(q.front());
        q.pop();
        c.reset();
        pump(q);
        pump(q2);

        BOOST_TEST_EQ(down, 1);
        BOOST_TEST(r2.done);
        BOOST_TEST(!r2.ec);
        // The broadcast was not handed on to the waiter that is still
        // queued; it owed nothing, because every waiter queued when
        // notify_all ran had already been woken.
        BOOST_TEST(!r3.done);

        cv.notify_one();
        pump(q2);
        BOOST_TEST(r3.done);
        BOOST_TEST(!r3.ec);
    }

    //------------------------------------------------------------

    // The classic usage: the caller owns the predicate, tests it before
    // waiting, and re-tests after every wakeup.
    void
    testPredicateLoop()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        async_condition cv;
        std::vector<int> box;
        std::vector<int> got;

        auto consumer = [](async_condition& c, std::vector<int>& in,
            std::vector<int>& out, int n) -> task<void>
        {
            while(static_cast<int>(out.size()) < n)
            {
                while(in.empty())
                {
                    auto [ec] = co_await c.wait();
                    if(ec)
                        co_return;
                }
                out.push_back(in.front());
                in.erase(in.begin());
            }
        };

        run_async(ex)(consumer(cv, box, got, 3));
        pump(q);
        BOOST_TEST(got.empty());

        // A notification with nothing produced is discarded, and the
        // consumer stays asleep.
        cv.notify_one();
        pump(q);
        BOOST_TEST(got.empty());

        for(int i = 1; i <= 3; ++i)
        {
            box.push_back(i);
            cv.notify_one();
            pump(q);
        }

        BOOST_TEST_EQ(got.size(), 3u);
        if(got.size() == 3u)
        {
            BOOST_TEST_EQ(got[0], 1);
            BOOST_TEST_EQ(got[1], 2);
            BOOST_TEST_EQ(got[2], 3);
        }
    }

    // Many waiters released at once, each resuming on the executor.
    void
    testManyWaiters()
    {
        constexpr int count = 64;
        std::queue<work_item> q;
        queuing_executor ex(q);
        async_condition cv;
        int woken = 0;

        auto t = [](async_condition& c, int& n) -> task<void>
        {
            auto [ec] = co_await c.wait();
            if(!ec)
                ++n;
        };

        for(int i = 0; i < count; ++i)
            run_async(ex)(t(cv, woken));
        pump(q);
        BOOST_TEST_EQ(woken, 0);

        cv.notify_all();
        BOOST_TEST_EQ(q.size(), static_cast<std::size_t>(count));
        pump(q);
        BOOST_TEST_EQ(woken, count);
    }

    // Posting a waiter can destroy it on the spot (here, a strand that
    // can no longer run it); notify_one must not touch a condition
    // variable that the destroyed frame owned.
    void
    testNotifyWhenPostDestroysOwner()
    {
        std::queue<work_item> q;
        auto ctx = std::make_unique<closable_test_context>();
        queuing_executor qe(q);
        qe.ctx_ = ctx.get();
        strand<queuing_executor> s{qe};
        async_condition* cv = nullptr;
        int down = 0;

        auto owner = [](async_condition*& out,
            destroy_count_t) -> task<void>
        {
            async_condition c;
            out = &c;
            std::ignore = co_await c.wait();
        };

        run_async(s, std::allocator<std::byte>{})(
            owner(cv, destroy_count_t(down)));
        pump(q);
        BOOST_TEST(cv != nullptr);

        ctx->shutdown();
        cv->notify_one();
        BOOST_TEST_EQ(down, 1);
    }

    // When the post destroys the waiter inline, forwarding re-enters
    // notify_one while the outer call is still unwinding. The recursion
    // is bounded by the waiter count and each level handles a distinct
    // waiter, so the notification walks the whole queue.
    void
    testForwardingRecursesUnderInlineTeardown()
    {
        constexpr int count = 8;
        std::queue<work_item> q;
        auto ctx = std::make_unique<closable_test_context>();
        queuing_executor qe(q);
        qe.ctx_ = ctx.get();
        strand<queuing_executor> s{qe};
        async_condition cv;
        int down = 0;

        auto t = [](async_condition& c, destroy_count_t) -> task<void>
        {
            std::ignore = co_await c.wait();
        };

        for(int i = 0; i < count; ++i)
            run_async(s, std::allocator<std::byte>{})(
                t(cv, destroy_count_t(down)));
        pump(q);
        BOOST_TEST_EQ(down, 0);

        // Every post now destroys its waiter on the spot.
        ctx->shutdown();
        cv.notify_one();
        BOOST_TEST_EQ(down, count);
    }

    // The same for notify_all.
    void
    testNotifyAllWhenPostDestroysOwner()
    {
        std::queue<work_item> q;
        auto ctx = std::make_unique<closable_test_context>();
        queuing_executor qe(q);
        qe.ctx_ = ctx.get();
        strand<queuing_executor> s{qe};
        async_condition* cv = nullptr;
        int down = 0;

        auto owner = [](async_condition*& out,
            destroy_count_t) -> task<void>
        {
            async_condition c;
            out = &c;
            std::ignore = co_await c.wait();
        };

        run_async(s, std::allocator<std::byte>{})(
            owner(cv, destroy_count_t(down)));
        pump(q);
        BOOST_TEST(cv != nullptr);

        ctx->shutdown();
        cv->notify_all();
        BOOST_TEST_EQ(down, 1);
    }

    void
    run()
    {
        testAwaitReadyAlwaysFalse();
        testNotifyWithNoWaiters();
        testNotifyOneWakesOldest();
        testNotifyAllWakesEveryone();
        testNotifyAllDoesNotWakeReWaiter();
        testNotifyOneWithInlineExecutor();
        testCancellation();
        testPreSignaledToken();
        testNotifyOneSkipsCanceledWaiter();
        testNotifyAllSkipsCanceledWaiter();
        testNotifyThenCancelNoDoubleResume();
        testCancellationWithInlineExecutor();
        testDestroyWhileSuspended();
        testDestroyHandleWhileSuspended();
        testDestroyCancelsWaiters();
        testNotifiedWaiterOutlivesCondition();
        testNotifiedWaiterAbandonedAfterCondition();
        testStopClaimedWaiterOutlivesCondition();
        testAbandonedWaiterForwardsNotifyOne();
        testForwardedNotifySkipsCanceledWaiter();
        testAbandonedWaiterDoesNotForwardNotifyAll();
        testPredicateLoop();
        testManyWaiters();
        testNotifyWhenPostDestroysOwner();
        testForwardingRecursesUnderInlineTeardown();
        testNotifyAllWhenPostDestroysOwner();
    }
};

TEST_SUITE(
    async_condition_test,
    "boost.capy.async_condition");

} // capy
} // boost
