//
// Copyright (c) 2025 Ruben Perez Hidalgo (rubenperez038 at gmail dot com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/ex/wait_until.hpp>

#include <boost/capy/concept/context_awaitable.hpp>
#include <boost/capy/error.hpp>
#include <boost/capy/ex/async_condition.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>

#include <deque>
#include <queue>
#include <stdexcept>
#include <stop_token>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include "test_helpers.hpp"

namespace boost {
namespace capy {

static_assert(ContextAwaitable<task<results<>>>);

struct wait_until_test
{
    // Records how a wait_until finished.
    struct record
    {
        bool done = false;
        std::error_code ec;
        int calls = 0;      // times the predicate was invoked
    };

    // Waits until `flag` is set, counting predicate invocations.
    static task<void>
    flag_waiter(async_condition& cv, bool const& flag, record& r)
    {
        auto [ec] = co_await wait_until(
            cv,
            [&]
            {
                ++r.calls;
                return flag;
            });
        r.ec = ec;
        r.done = true;
    }

    //------------------------------------------------------------

    // A predicate that already holds completes without ever queuing a
    // waiter, so a later notify finds nothing to wake.
    void
    testPredicateAlreadyTrue()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        async_condition cv;
        bool flag = true;
        record r;

        run_async(ex)(flag_waiter(cv, flag, r));
        pump(q);

        BOOST_TEST(r.done);
        BOOST_TEST(!r.ec);
        BOOST_TEST_EQ(r.calls, 1);
    }

    // The predicate is re-tested after a wakeup, and a notification
    // that leaves it false puts the waiter back to sleep.
    void
    testReTestsAfterWakeup()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        async_condition cv;
        bool flag = false;
        record r;

        run_async(ex)(flag_waiter(cv, flag, r));
        pump(q);
        BOOST_TEST(!r.done);
        BOOST_TEST_EQ(r.calls, 1);

        // Woken while the predicate is still false: back to sleep.
        cv.notify_one();
        pump(q);
        BOOST_TEST(!r.done);
        BOOST_TEST_EQ(r.calls, 2);

        // Woken once the predicate holds.
        flag = true;
        cv.notify_one();
        pump(q);
        BOOST_TEST(r.done);
        BOOST_TEST(!r.ec);
        BOOST_TEST_EQ(r.calls, 3);
    }

    // notify_all wakes every waiter, and each decides for itself
    // whether its predicate is satisfied.
    void
    testBroadcastReTestsEachWaiter()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        async_condition cv;
        bool a = false, b = false;
        record ra, rb;

        run_async(ex)(flag_waiter(cv, a, ra));
        run_async(ex)(flag_waiter(cv, b, rb));
        pump(q);

        a = true;
        cv.notify_all();
        pump(q);

        BOOST_TEST(ra.done);
        BOOST_TEST(!ra.ec);
        BOOST_TEST(!rb.done);

        b = true;
        cv.notify_all();
        pump(q);
        BOOST_TEST(rb.done);
        BOOST_TEST(!rb.ec);
    }

    // A stop request while the predicate is false completes the wait
    // with error::canceled.
    void
    testCancellation()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        std::stop_source ss;
        async_condition cv;
        bool flag = false;
        record r;

        run_async(ex, ss.get_token())(flag_waiter(cv, flag, r));
        pump(q);
        BOOST_TEST(!r.done);

        ss.request_stop();
        pump(q);

        BOOST_TEST(r.done);
        BOOST_TEST(r.ec == make_error_code(error::canceled));
    }

    // A token already stopped when the wait begins cancels it, but only
    // if the predicate does not already hold.
    void
    testPreSignaledToken()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        std::stop_source ss;
        ss.request_stop();
        async_condition cv;
        bool flag = false;
        record r;

        run_async(ex, ss.get_token())(flag_waiter(cv, flag, r));
        pump(q);

        BOOST_TEST(r.done);
        BOOST_TEST(r.ec == make_error_code(error::canceled));
        BOOST_TEST_EQ(r.calls, 1);
    }

    // A satisfied predicate wins over a pending stop request: there is
    // nothing left to wait for, so the wait succeeds.
    void
    testSatisfiedPredicateBeatsStop()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        std::stop_source ss;
        ss.request_stop();
        async_condition cv;
        bool flag = true;
        record r;

        run_async(ex, ss.get_token())(flag_waiter(cv, flag, r));
        pump(q);

        BOOST_TEST(r.done);
        BOOST_TEST(!r.ec);
    }

    // Destroying the condition variable while a predicate is still
    // unsatisfied cancels the wait rather than leaving it stuck.
    void
    testConditionDestroyedWhileWaiting()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        bool flag = false;
        record r;

        {
            async_condition cv;
            run_async(ex)(flag_waiter(cv, flag, r));
            pump(q);
            BOOST_TEST(!r.done);
        }
        pump(q);

        BOOST_TEST(r.done);
        BOOST_TEST(r.ec == make_error_code(error::canceled));
    }

    // The predicate is stored by value and invoked as an lvalue, so a
    // mutable callable keeps its state across wakeups.
    void
    testPredicateKeepsStateAcrossWakeups()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        async_condition cv;
        bool done = false;
        std::error_code ec;

        auto t = [](async_condition& c, bool& d, std::error_code& e)
            -> task<void>
        {
            // Satisfied only on its third invocation.
            int n = 0;
            auto [res] = co_await wait_until(
                c,
                [n]() mutable { return ++n == 3; });
            e = res;
            d = true;
        };

        run_async(ex)(t(cv, done, ec));
        pump(q);
        BOOST_TEST(!done);

        cv.notify_one();
        pump(q);
        BOOST_TEST(!done);

        cv.notify_one();
        pump(q);
        BOOST_TEST(done);
        BOOST_TEST(!ec);
    }

    // The realistic shape: a producer pushes work and notifies, a
    // consumer drains it through wait_until.
    void
    testProducerConsumer()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        async_condition cv;
        std::deque<int> items;
        std::vector<int> got;

        auto consumer = [](
            async_condition& c,
            std::deque<int>& in,
            std::vector<int>& out) -> task<void>
        {
            for(;;)
            {
                auto [ec] = co_await wait_until(
                    c, [&] { return !in.empty(); });
                if(ec)
                    co_return;
                auto v = in.front();
                in.pop_front();
                if(v < 0)
                    co_return;
                out.push_back(v);
            }
        };

        run_async(ex)(consumer(cv, items, got));
        pump(q);
        BOOST_TEST(got.empty());

        for(int v : {1, 2, 3})
        {
            items.push_back(v);
            cv.notify_one();
            pump(q);
        }

        // Two items arriving before the consumer runs are drained by
        // two passes of the loop.
        items.push_back(4);
        items.push_back(-1);
        cv.notify_one();
        pump(q);

        BOOST_TEST_EQ(got.size(), 4u);
        BOOST_TEST(got == (std::vector<int>{1, 2, 3, 4}));
    }

    // An exception from the predicate propagates out of the co_await
    // and leaves no waiter queued.
    void
    testPredicateThrows()
    {
        std::queue<work_item> q;
        queuing_executor ex(q);
        async_condition cv;
        bool caught = false;

        auto t = [](async_condition& c, bool& flag) -> task<void>
        {
            try
            {
                std::ignore = co_await wait_until(
                    c, [] () -> bool { throw std::runtime_error("x"); });
            }
            catch(std::runtime_error const&)
            {
                flag = true;
            }
        };

        run_async(ex)(t(cv, caught));
        pump(q);

        BOOST_TEST(caught);
        // Nothing was queued, so a notification finds no waiter.
        cv.notify_all();
        BOOST_TEST(q.empty());
    }

    void
    run()
    {
        testPredicateAlreadyTrue();
        testReTestsAfterWakeup();
        testBroadcastReTestsEachWaiter();
        testCancellation();
        testPreSignaledToken();
        testSatisfiedPredicateBeatsStop();
        testConditionDestroyedWhileWaiting();
        testPredicateKeepsStateAcrossWakeups();
        testProducerConsumer();
        testPredicateThrows();
    }
};

TEST_SUITE(
    wait_until_test,
    "boost.capy.wait_until");

} // capy
} // boost
