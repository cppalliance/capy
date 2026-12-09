//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// C++20 driver verifying ABI/layout compatibility with a C++17 TU
// linked against a C++20-compiled Boost::capy.
#include <boost/capy/ex/any_executor.hpp>
#include <boost/capy/ex/executor_ref.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/run_sync.hpp>
#include <boost/capy/ex/strand.hpp>
#include <boost/capy/ex/thread_pool.hpp>
#include <boost/capy/task.hpp>

#include "test_suite.hpp"

#include <atomic>

#if !BOOST_CAPY_HAS_COROUTINES
# error "cross_cxx20_driver.cpp must be compiled with C++20 coroutines"
#endif

namespace boost {
namespace capy {
namespace cross_test {

bool cxx17_post_via_ref_and_any(
    executor_ref er,
    any_executor ae,
    thread_pool::executor_type tp_ex,
    strand<thread_pool::executor_type> st,
    std::atomic<int>& count);

executor_ref
cxx17_make_executor_ref(thread_pool::executor_type const& ex) noexcept;

any_executor
cxx17_make_any_executor(thread_pool::executor_type const& ex);

executor_ref
cxx17_make_sync_executor_ref(sync_executor const& ex) noexcept;

any_executor
cxx17_make_sync_any_executor();

} // namespace cross_test

namespace {

struct cxx20_counter_node : work_node
{
    std::atomic<int>* count;

    static void do_resume(work_node* p)
    {
        auto* self = static_cast<cxx20_counter_node*>(p);
        self->count->fetch_add(1, std::memory_order_release);
        delete self;
    }

    static void do_destroy(work_node* p) noexcept
    {
        delete static_cast<cxx20_counter_node*>(p);
    }

    explicit cxx20_counter_node(std::atomic<int>& c) noexcept
        : work_node{&do_resume, &do_destroy, nullptr}
        , count(&c)
    {
    }
};

task<int> bump_task(int x)
{
    co_return x + 10;
}

} // namespace

struct cxx20_lib_to_cxx17_test
{
    void
    testCrossBoundary()
    {
        thread_pool pool(2);
        auto ex = pool.get_executor();
        strand<thread_pool::executor_type> st(ex);

        executor_ref er(ex);
        any_executor ae(ex);

        std::atomic<int> count{0};
        BOOST_TEST(cross_test::cxx17_post_via_ref_and_any(
            er, ae, ex, st, count));

        // Wrappers built in the C++17 TU support equality, target<Ex>(),
        // and post() when called from C++20
        executor_ref er_from_17 = cross_test::cxx17_make_executor_ref(ex);
        any_executor ae_from_17 = cross_test::cxx17_make_any_executor(ex);
        BOOST_TEST(er_from_17 == er);
        BOOST_TEST(ae_from_17 == ae);
        BOOST_TEST(er_from_17.target<thread_pool::executor_type>() != nullptr);
        BOOST_TEST(ae_from_17.target<thread_pool::executor_type>() != nullptr);
        er_from_17.post(work_item(new cxx20_counter_node(count)));
        ae_from_17.post(work_item(new cxx20_counter_node(count)));

        // C++20 dispatch on strand and thread_pool must not be clobbered
        // by C++17 instantiations of vtable_for / any_executor::impl
        std::atomic<int> coro_sum{0};
        run_async(
            st,
            [&](int v) { coro_sum.fetch_add(v, std::memory_order_relaxed); })(
            bump_task(5));
        run_async(
            er,
            [&](int v) { coro_sum.fetch_add(v, std::memory_order_relaxed); })(
            bump_task(7));
        run_async(
            ae,
            [&](int v) { coro_sum.fetch_add(v, std::memory_order_relaxed); })(
            bump_task(9));

        pool.join();
        BOOST_TEST_EQ(count.load(), 6);
        BOOST_TEST_EQ(coro_sum.load(), 15 + 17 + 19);

        sync_executor sex = get_sync_context().get_executor();
        executor_ref ser_from_17 = cross_test::cxx17_make_sync_executor_ref(sex);
        any_executor sae_from_17 = cross_test::cxx17_make_sync_any_executor();
        BOOST_TEST(ser_from_17 == executor_ref(sex));
        BOOST_TEST(sae_from_17 == any_executor(sex));
        BOOST_TEST(ser_from_17.context().target<sync_context>() != nullptr);
        BOOST_TEST(sae_from_17.context().target<sync_context>() != nullptr);
        BOOST_TEST_EQ(run_sync()(bump_task(32)), 42);
    }

    void
    run()
    {
        testCrossBoundary();
    }
};

TEST_SUITE(
    cxx20_lib_to_cxx17_test,
    "boost.capy.cxx17.cross_20_to_17");

} // namespace capy
} // namespace boost
