//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained under C++17.
#include <boost/capy/ex/work.hpp>

#include "test_suite.hpp"

#include <type_traits>
#include <utility>

#if BOOST_CAPY_CXX_VERSION != 201703L
# error "test/cxx17/work.cpp must be compiled as C++17"
#endif

#if BOOST_CAPY_HAS_COROUTINES
# error "C++20 coroutines must not be enabled in test/cxx17/work.cpp"
#endif

#if BOOST_CAPY_HAS_CONCEPTS
# error "C++20 concepts must not be enabled in test/cxx17/work.cpp"
#endif

namespace boost {
namespace capy {

namespace {

static_assert(std::is_standard_layout<work_node>::value, "work_node must be standard-layout");
static_assert(sizeof(work_node) == 3 * sizeof(void*), "work_node must be 3 pointers");

struct test_node : work_node
{
    int* resumed = nullptr;
    int* destroyed = nullptr;
    int id = 0;

    static void do_resume(work_node* p)
    {
        auto* self = static_cast<test_node*>(p);
        ++(*self->resumed);
    }

    static void do_destroy(work_node* p) noexcept
    {
        auto* self = static_cast<test_node*>(p);
        ++(*self->destroyed);
    }

    test_node(int& r, int& d, int i = 0) noexcept
        : work_node{&do_resume, &do_destroy, nullptr}
        , resumed(&r)
        , destroyed(&d)
        , id(i)
    {
    }
};

} // namespace

struct work_cxx17_test
{
    void
    testWorkItem()
    {
        int resumed = 0;
        int destroyed = 0;

        {
            work_item empty;
            BOOST_TEST(!empty);
            BOOST_TEST(empty.target() == nullptr);
            BOOST_TEST(empty.release() == nullptr);
            empty.reset();
        }

        {
            test_node n(resumed, destroyed, 1);
            work_item w(&n);
            BOOST_TEST(static_cast<bool>(w));
            BOOST_TEST(w.target() == &n);

            work_item moved(std::move(w));
            BOOST_TEST(!w);
            BOOST_TEST(moved.target() == &n);

            moved.resume();
            BOOST_TEST(!moved);
            BOOST_TEST_EQ(resumed, 1);
            BOOST_TEST_EQ(destroyed, 0);
        }

        {
            test_node n(resumed, destroyed, 2);
            work_item w(&n);
            w();
            BOOST_TEST(!w);
            BOOST_TEST_EQ(resumed, 2);
            BOOST_TEST_EQ(destroyed, 0);
        }

        {
            test_node n(resumed, destroyed, 3);
            {
                work_item w(&n);
            }
            BOOST_TEST_EQ(resumed, 2);
            BOOST_TEST_EQ(destroyed, 1);
        }

        {
            test_node n1(resumed, destroyed, 4);
            test_node n2(resumed, destroyed, 5);
            work_item w1(&n1);
            work_item w2(&n2);
            w1 = std::move(w2);
            BOOST_TEST_EQ(destroyed, 2);
            BOOST_TEST(w1.target() == &n2);
            BOOST_TEST(!w2);
            auto* raw = w1.release();
            BOOST_TEST(raw == &n2);
            BOOST_TEST(!w1);
        }
        BOOST_TEST_EQ(destroyed, 2);
    }

    void
    testWorkQueue()
    {
        int resumed = 0;
        int destroyed = 0;

        test_node n1(resumed, destroyed, 1);
        test_node n2(resumed, destroyed, 2);
        test_node n3(resumed, destroyed, 3);

        work_queue q;
        BOOST_TEST(q.empty());

        q.push(work_item(&n1));
        q.push(&n2);
        q.push_front(work_item(&n3));
        BOOST_TEST(!q.empty());

        auto i1 = q.pop();
        BOOST_TEST(i1.target() == &n3);
        i1.resume();

        auto i2 = q.pop();
        BOOST_TEST(i2.target() == &n1);
        i2.reset();

        work_queue q2;
        q2.splice(std::move(q));
        BOOST_TEST(q.empty());
        BOOST_TEST(!q2.empty());

        auto i3 = q2.pop();
        BOOST_TEST(i3.target() == &n2);
        i3.resume();
        BOOST_TEST(q2.empty());

        BOOST_TEST_EQ(resumed, 2);
        BOOST_TEST_EQ(destroyed, 1);

        {
            work_queue q3;
            q3.push(&n1);
            q3.push(&n2);
        }
        BOOST_TEST_EQ(destroyed, 3);
    }

    void
    run()
    {
        testWorkItem();
        testWorkQueue();
    }
};

TEST_SUITE(
    work_cxx17_test,
    "boost.capy.cxx17.work");

} // namespace capy
} // namespace boost
