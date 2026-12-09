//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// C++20 consumer linked against a C++17-compiled boost_capy library.
#include <boost/capy/ex/any_executor.hpp>
#include <boost/capy/ex/executor_ref.hpp>
#include <boost/capy/ex/recycling_memory_resource.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/run_sync.hpp>
#include <boost/capy/ex/strand.hpp>
#include <boost/capy/ex/system_context.hpp>
#include <boost/capy/ex/thread_pool.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/test/run_blocking.hpp>

#include "test_suite.hpp"

#include <atomic>

#if !BOOST_CAPY_HAS_COROUTINES
# error "cross_cxx20.cpp must be compiled with C++20 coroutines"
#endif

namespace boost {
namespace capy {

namespace {

task<int> add_one(int x)
{
    co_return x + 1;
}

task<int> compute_on_strand(strand<thread_pool::executor_type> s, int x)
{
    BOOST_TEST(s.running_in_this_thread());
    int v = co_await add_one(x);
    BOOST_TEST(s.running_in_this_thread());
    co_return v * 2;
}

} // namespace

struct cxx17_lib_to_cxx20_test
{
    void
    testThreadPoolAndStrand()
    {
        thread_pool pool(2);
        auto ex = pool.get_executor();

        std::atomic<int> sum{0};
        run_async(
            ex,
            [&](int v) { sum.fetch_add(v, std::memory_order_relaxed); })(
            add_one(41));

        strand<thread_pool::executor_type> s(ex);
        run_async(
            s,
            [&](int v) { sum.fetch_add(v, std::memory_order_relaxed); })(
            compute_on_strand(s, 10));

        executor_ref er(ex);
        run_async(
            er,
            [&](int v) { sum.fetch_add(v, std::memory_order_relaxed); })(
            add_one(5));

        any_executor ae(ex);
        run_async(
            ae,
            [&](int v) { sum.fetch_add(v, std::memory_order_relaxed); })(
            add_one(3));

        pool.join();
        BOOST_TEST_EQ(sum.load(), 42 + 22 + 6 + 4);
    }

    void
    testRunBlockingAndResources()
    {
        int out = 0;
        test::run_blocking([&](int v) { out = v; })(add_one(99));
        BOOST_TEST_EQ(out, 100);

        BOOST_TEST_EQ(run_sync()(add_one(20)), 21);
        BOOST_TEST(get_sync_context().target<sync_context>() != nullptr);

        auto* mr = get_recycling_memory_resource();
        BOOST_TEST(mr != nullptr);
        void* p = mr->allocate(128, 16);
        BOOST_TEST(p != nullptr);
        mr->deallocate(p, 128, 16);

        auto& sys = get_system_context();
        int sys_out = 0;
        std::atomic<bool> done{false};
        run_async(
            sys.get_executor(),
            [&](int v) {
                sys_out = v;
                done.store(true, std::memory_order_release);
            })(add_one(7));
        while(!done.load(std::memory_order_acquire))
            ;
        BOOST_TEST_EQ(sys_out, 8);
    }

    void
    run()
    {
        testThreadPoolAndStrand();
        testRunBlockingAndResources();
    }
};

TEST_SUITE(
    cxx17_lib_to_cxx20_test,
    "boost.capy.cxx17.cross_17_to_20");

} // namespace capy
} // namespace boost
