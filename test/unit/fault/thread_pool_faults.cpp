//
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#include <boost/capy/ex/thread_pool.hpp>

#include <boost/capy/ex/coro_chain.hpp>

#include "fault.hpp"
#include "test_suite.hpp"

#include <cerrno>
#include <coroutine>
#include <limits>
#include <new>
#include <system_error>

namespace boost {
namespace capy {

namespace {

using test::fault::alloc_fault_scope;
using test::fault::fault_scope;
using test::fault::hook_is_live;
using test::fault::sys;

// An nth no test reaches: the arm only counts calls.
constexpr unsigned count_only = std::numeric_limits<unsigned>::max();

} // namespace

// A worker thread that fails to start surfaces as a throw from post(),
// and the next post() starts only the workers that are missing.
struct thread_pool_faults_test
{
    // The second worker fails to start, so the retry starts one.
    void
    testRetryStartsOnlyMissingThreads()
    {
        chain_state s1, s2;
        s1.bind_root(std::noop_coroutine());
        s1.arm_root();
        s2.bind_root(std::noop_coroutine());
        s2.arm_root();
        coro_chain c1 = coro_chain::from_address(&s1);
        coro_chain c2 = coro_chain::from_address(&s2);
        thread_pool pool(2);

        {
            fault_scope fault(sys::pthread_create, EAGAIN, 2);
            BOOST_TEST_THROWS(
                pool.get_executor().post(std::move(c1)), std::system_error);
            BOOST_TEST(fault.fired());
        }
        {
            fault_scope counter(sys::pthread_create, EAGAIN, count_only);
            pool.get_executor().post(std::move(c2));
            BOOST_TEST_EQ(counter.count(), 1u);
        }

        pool.join();
        std::ignore = c1.release_handle();
        std::ignore = c2.release_handle();
    }

    // The first worker fails to start, so the retry starts both.
    void
    testRetryAfterFirstThreadFails()
    {
        chain_state s1, s2;
        s1.bind_root(std::noop_coroutine());
        s1.arm_root();
        s2.bind_root(std::noop_coroutine());
        s2.arm_root();
        coro_chain c1 = coro_chain::from_address(&s1);
        coro_chain c2 = coro_chain::from_address(&s2);
        thread_pool pool(2);

        {
            fault_scope fault(sys::pthread_create, EAGAIN);
            BOOST_TEST_THROWS(
                pool.get_executor().post(std::move(c1)), std::system_error);
            BOOST_TEST(fault.fired());
        }
        {
            fault_scope counter(sys::pthread_create, EAGAIN, count_only);
            pool.get_executor().post(std::move(c2));
            BOOST_TEST_EQ(counter.count(), 2u);
        }

        pool.join();
        std::ignore = c1.release_handle();
        std::ignore = c2.release_handle();
    }

    // Each allocation the constructor makes fails in turn; every
    // failed construction must release what it allocated before it.
    void
    testConstructorReleasesOnBadAlloc()
    {
        if(!alloc_fault_scope::available())
        {
            test_suite::log << "allocation faults unavailable; skipping\n";
            return;
        }

        // The frame-allocator default is a lazily created static,
        // which would otherwise count as a leak of the first pass.
        {
            thread_pool warm(1);
        }

        unsigned failures = 0;
        for(unsigned nth = 1; nth <= 64; ++nth)
        {
            bool threw = false;
            bool fired = false;
            long live = 0;
            {
                alloc_fault_scope fault(nth);
                try
                {
                    thread_pool pool(1);
                }
                catch(std::bad_alloc const&)
                {
                    threw = true;
                }
                fired = fault.fired();
                live = fault.live();
            }
            BOOST_TEST_EQ(threw, fired);
            BOOST_TEST_EQ(live, 0);
            if(!threw)
                break;
            ++failures;
        }
        BOOST_TEST_GT(failures, 0u);
    }

    void
    run()
    {
        testConstructorReleasesOnBadAlloc();
        if(!hook_is_live(sys::pthread_create))
        {
            test_suite::log << "pthread_create hook not live; skipping\n";
            return;
        }
        testRetryStartsOnlyMissingThreads();
        testRetryAfterFirstThreadFails();
    }
};

TEST_SUITE(
    thread_pool_faults_test,
    "boost.capy.fault.thread_pool");

} // capy
} // boost
