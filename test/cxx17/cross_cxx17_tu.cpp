//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// C++17 translation unit linked against a C++20-compiled Boost::capy.
#include <boost/capy/ex/any_executor.hpp>
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/executor_ref.hpp>
#include <boost/capy/ex/run_sync.hpp>
#include <boost/capy/ex/strand.hpp>
#include <boost/capy/ex/thread_pool.hpp>
#include <boost/capy/ex/work.hpp>
#include <boost/capy/ex/work_guard.hpp>

#include <atomic>
#include <utility>

#if BOOST_CAPY_CXX_VERSION != 201703L
# error "cross_cxx17_tu.cpp must be compiled as C++17"
#endif

#if BOOST_CAPY_HAS_COROUTINES
# error "C++20 coroutines must not be enabled in cross_cxx17_tu.cpp"
#endif

namespace boost {
namespace capy {
namespace cross_test {

namespace {

struct counter_node : work_node
{
    std::atomic<int>* count;

    static void do_resume(work_node* p)
    {
        auto* self = static_cast<counter_node*>(p);
        self->count->fetch_add(1, std::memory_order_release);
        delete self;
    }

    static void do_destroy(work_node* p) noexcept
    {
        delete static_cast<counter_node*>(p);
    }

    explicit counter_node(std::atomic<int>& c) noexcept
        : work_node{&do_resume, &do_destroy, nullptr}
        , count(&c)
    {
    }
};

} // namespace

bool
cxx17_post_via_ref_and_any(
    executor_ref er,
    any_executor ae,
    thread_pool::executor_type tp_ex,
    strand<thread_pool::executor_type> st,
    std::atomic<int>& count)
{
    if(!er || !ae)
        return false;
    if(er.target<thread_pool::executor_type>() == nullptr)
        return false;
    if(ae.target<thread_pool::executor_type>() == nullptr)
        return false;
    if(&er.context() != &tp_ex.context())
        return false;
    if(&ae.context() != &tp_ex.context())
        return false;

    auto wg1 = make_work_guard(er);
    auto wg2 = make_work_guard(ae);

    er.post(work_item(new counter_node(count)));
    ae.post(work_item(new counter_node(count)));
    tp_ex.post(work_item(new counter_node(count)));
    st.post(work_item(new counter_node(count)));

    return wg1.owns_work() && wg2.owns_work();
}

executor_ref
cxx17_make_executor_ref(thread_pool::executor_type const& ex) noexcept
{
    return executor_ref(ex);
}

any_executor
cxx17_make_any_executor(thread_pool::executor_type const& ex)
{
    return any_executor(ex);
}

executor_ref
cxx17_make_sync_executor_ref(sync_executor const& ex) noexcept
{
    return executor_ref(ex);
}

any_executor
cxx17_make_sync_any_executor()
{
    return any_executor(get_sync_context().get_executor());
}

} // namespace cross_test
} // namespace capy
} // namespace boost
