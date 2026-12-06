//
// Copyright (c) 2026 Steve Gerbino
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Full program shown in pages/4.coroutines/4d.executors.adoc.

#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/ex/executor_ref.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/thread_pool.hpp>
#include <boost/capy/task.hpp>

#include <coroutine>
#include <semaphore>
#include <utility>

namespace capy = boost::capy;

namespace {

capy::coro_chain parked;
std::binary_semaphore parked_ready{0};

// Suspends its coroutine and publishes the chain so another
// thread can schedule the resumption.
struct park
{
    bool await_ready() const noexcept { return false; }

    std::coroutine_handle<> await_suspend(
        std::coroutine_handle<> h, capy::await_context const* env)
    {
        parked = env->park(h);
        parked_ready.release();
        return std::noop_coroutine();
    }

    void await_resume() {}
};

capy::task<void> parked_task()
{
    co_await park{};
}

// Launch a coroutine on the pool and block until it has parked,
// leaving its coro_chain ready to be scheduled.
capy::coro_chain make_suspended_work(capy::thread_pool& pool)
{
    capy::run_async(pool.get_executor())(parked_task());
    parked_ready.acquire();
    return std::move(parked);
}

} // namespace

// tag::full[]
void schedule_work(capy::executor_ref ex, capy::coro_chain c)
{
    ex.post(std::move(c));  // Works with any executor
}

int main()
{
    capy::thread_pool pool;
    auto pool_ex = pool.get_executor();
    capy::executor_ref ex = pool_ex;  // Type erasure; pool_ex must outlive ex

    capy::coro_chain c = make_suspended_work(pool);  // a coroutine parked on the pool
    schedule_work(ex, std::move(c));
    pool.join();
}
// end::full[]
