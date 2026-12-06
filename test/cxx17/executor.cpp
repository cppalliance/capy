//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that ex headers compile under C++17 with dispatch gated out.
#include <boost/capy/ex/any_executor.hpp>
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/executor_ref.hpp>
#include <boost/capy/ex/strand.hpp>
#include <boost/capy/ex/system_context.hpp>
#include <boost/capy/ex/thread_pool.hpp>
#include <boost/capy/ex/work_guard.hpp>

#include "test_suite.hpp"

#include <cstddef>
#include <cstdlib>
#include <memory>
#include <utility>

#if BOOST_CAPY_CXX_VERSION != 201703L
# error "test/cxx17/executor.cpp must be compiled as C++17"
#endif

#if BOOST_CAPY_HAS_COROUTINES
# error "C++20 coroutines must not be enabled in test/cxx17/executor.cpp"
#endif

static_assert(
    sizeof(boost::capy::detail::executor_vtable) == 7 * sizeof(void*));
static_assert(
    offsetof(boost::capy::detail::executor_vtable, equals) == 5 * sizeof(void*));
static_assert(
    offsetof(boost::capy::detail::executor_vtable, type_id) == 6 * sizeof(void*));
static_assert(
    sizeof(boost::capy::executor_ref) == 2 * sizeof(void*));
static_assert(
    sizeof(boost::capy::any_executor) == sizeof(std::shared_ptr<void>));

namespace boost {
namespace capy {

namespace {

struct cxx17_node : work_node
{
    int* resumed = nullptr;
    int* destroyed = nullptr;

    static void BOOST_CAPY_CORO_ABI do_resume(frame_cb* p)
    {
        auto* self = static_cast<cxx17_node*>(p);
        ++(*self->resumed);
    }

    static void BOOST_CAPY_CORO_ABI do_destroy(frame_cb* p) noexcept
    {
        auto* self = static_cast<cxx17_node*>(p);
        ++(*self->destroyed);
    }

    cxx17_node(int& r, int& d) noexcept
        : work_node{{&do_resume, &do_destroy}, nullptr}
        , resumed(&r)
        , destroyed(&d)
    {
    }
};

struct cxx17_executor
{
    work_queue* q = nullptr;
    int* work_count = nullptr;
    int id = 0;

    execution_context& context() const noexcept
    {
        std::abort();
    }

    void on_work_started() const noexcept
    {
        ++(*work_count);
    }

    void on_work_finished() const noexcept
    {
        --(*work_count);
    }

    void post(work_item&& w) const
    {
        q->push(std::move(w));
    }

    bool operator==(cxx17_executor const& other) const noexcept
    {
        return id == other.id && q == other.q;
    }
};

} // namespace

struct executor_cxx17_test
{
    void
    testExecutorRef()
    {
        work_queue q;
        int work_count = 0;
        cxx17_executor ex{&q, &work_count, 1};
        cxx17_executor ex2{&q, &work_count, 2};

        executor_ref r(ex);
        BOOST_TEST(static_cast<bool>(r));
        BOOST_TEST(r.target<cxx17_executor>() == &ex);

        executor_ref r2(ex2);
        BOOST_TEST(r == r);
        BOOST_TEST(!(r == r2));

        {
            work_guard<executor_ref> wg(r);
            BOOST_TEST_EQ(work_count, 1);
            BOOST_TEST(wg.owns_work());
        }
        BOOST_TEST_EQ(work_count, 0);

        int resumed = 0;
        int destroyed = 0;
        cxx17_node n(resumed, destroyed);
        r.post(work_item(&n));
        BOOST_TEST(!q.empty());
        q.pop().resume();
        BOOST_TEST_EQ(resumed, 1);
        BOOST_TEST_EQ(destroyed, 0);
    }

    void
    testAnyExecutor()
    {
        work_queue q;
        int work_count = 0;
        cxx17_executor ex{&q, &work_count, 7};

        any_executor ae(ex);
        BOOST_TEST(static_cast<bool>(ae));
        BOOST_TEST(ae.target<cxx17_executor>() != nullptr);
        BOOST_TEST_EQ(ae.target<cxx17_executor>()->id, 7);

        auto wg = make_work_guard(ae);
        BOOST_TEST_EQ(work_count, 1);
        wg.reset();
        BOOST_TEST_EQ(work_count, 0);

        int resumed = 0;
        int destroyed = 0;
        cxx17_node n(resumed, destroyed);
        ae.post(work_item(&n));
        BOOST_TEST(!q.empty());
        q.pop().resume();
        BOOST_TEST_EQ(resumed, 1);
        BOOST_TEST_EQ(destroyed, 0);
    }

    void
    run()
    {
        testExecutorRef();
        testAnyExecutor();
    }
};

TEST_SUITE(
    executor_cxx17_test,
    "boost.capy.cxx17.executor");

} // namespace capy
} // namespace boost
