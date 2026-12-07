//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Demo 1: Real BDE C++17 Boundary & Unified FIFO work_queue
//
// Links real Bloomberg BDE (bslma::TestAllocator, bdlma::ConcurrentMultipoolAllocator,
// and bdlmt::ThreadPool) compiled in a C++17 translation unit with C++20 Capy
// coroutines.

#include "bde_legacy_tu.hpp"

#include <boost/capy/concept/executor.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/strand.hpp>
#include <boost/capy/ex/thread_pool.hpp>
#include <boost/capy/task.hpp>

#include <bdlma_concurrentmultipoolallocator.h>
#include <bslma_testallocator.h>

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <iostream>
#include <mutex>
#include <utility>
#include <vector>

/*
    Implementation overview:
    - bde_legacy_tu.cpp compiles strictly as C++17 against real BDE headers
      (<bslma_allocator.h>, <bdlmt_threadpool.h>) without <coroutine> and
      exposes legacy_io_op and callback_work over Capy's work_node ABI.
    - Part 1a passes a real bdlma::ConcurrentMultipoolAllocator (backed by
      bslma::TestAllocator) to both capy::thread_pool::set_frame_allocator()
      and C++17 submit_legacy_batch(), verifying FIFO order and zero leaks.
    - Part 1b wraps a real BloombergLP::bdlmt::ThreadPool as a Capy Executor
      via std::allocate_shared<work_item> using bslma::Allocator. For the
      abrupt-shutdown test, ~unwind_probe() fires inside bdlmt::ThreadPool::
      shutdown()'s queue pop loop before worker joining begins, waking the
      gated worker cleanly with zero deadlock.
*/

namespace capy = boost::capy;
namespace bslma = BloombergLP::bslma;
namespace bdlma = BloombergLP::bdlma;

static_assert(capy::Executor<bde_demo::bdlmt_pool_executor>);

namespace {

capy::task<void> record_coro(
    std::vector<int>& log,
    std::mutex& mtx,
    int value)
{
    std::lock_guard<std::mutex> lk(mtx);
    log.push_back(value);
    co_return;
}

capy::task<int> double_value(int x)
{
    co_return x * 2;
}

struct unwind_probe
{
    std::atomic<int>* count = nullptr;
    std::mutex* gate_mtx = nullptr;
    std::condition_variable* gate_cv = nullptr;
    bool* release_worker = nullptr;

    unwind_probe(
        std::atomic<int>& c,
        std::mutex& m,
        std::condition_variable& cv,
        bool& rel) noexcept
        : count(&c)
        , gate_mtx(&m)
        , gate_cv(&cv)
        , release_worker(&rel)
    {
    }

    unwind_probe(unwind_probe&& other) noexcept
        : count(std::exchange(other.count, nullptr))
        , gate_mtx(other.gate_mtx)
        , gate_cv(other.gate_cv)
        , release_worker(other.release_worker)
    {
    }

    unwind_probe(unwind_probe const&) = delete;
    unwind_probe& operator=(unwind_probe const&) = delete;
    unwind_probe& operator=(unwind_probe&&) = delete;

    ~unwind_probe()
    {
        if(count)
        {
            count->fetch_add(1, std::memory_order_relaxed);
            {
                std::lock_guard<std::mutex> lk(*gate_mtx);
                *release_worker = true;
            }
            gate_cv->notify_all();
        }
    }
};

capy::task<void> parked_coro(unwind_probe probe, std::atomic<bool>& body_ran)
{
    (void)probe;
    body_ran.store(true, std::memory_order_relaxed);
    co_return;
}

void test_cpp17_to_capy_strand()
{
    bslma::TestAllocator ta("demo1a", false);
    {
        bdlma::ConcurrentMultipoolAllocator multipool(&ta);

        capy::thread_pool pool(2);
        pool.set_frame_allocator(&multipool);
        capy::strand<capy::thread_pool::executor_type> st(pool.get_executor());

        std::vector<int> log;
        std::mutex log_mtx;

        // Intrusive zero-allocation legacy operation living in C++17 code.
        bde_demo::legacy_io_op intrusive_op(log, log_mtx, 202);

        // 1. Submit C++20 coroutine first.
        capy::run_async(st, &multipool)(record_coro(log, log_mtx, 100));

        // 2. Submit C++17 batch from the strictly C++17 translation unit.
        bde_demo::submit_legacy_batch(
            st, &multipool, intrusive_op, log, log_mtx, 201, 203);

        // 3. Submit another C++20 coroutine after the legacy batch.
        capy::run_async(st, &multipool)(record_coro(log, log_mtx, 300));

        pool.join();

        bde_demo::check(intrusive_op.completed);
        bde_demo::check(!intrusive_op.abandoned);
        bde_demo::check(log == std::vector<int>{100, 201, 202, 203, 300});
    }

    bde_demo::check(ta.numBlocksInUse() == 0);
    bde_demo::check(ta.numAllocations() > 0);
    bde_demo::check(ta.numAllocations() == ta.numDeallocations());

    std::cout << "[Demo 1a] Unified FIFO strand (real bdlma::ConcurrentMultipoolAllocator): "
              << "5 items in order, " << ta.numAllocations() << " backing allocs, 0 leaked\n";
}

void test_bdlmt_threadpool_as_capy_executor()
{
    bslma::TestAllocator ta("demo1b", false);
    {
        bdlma::ConcurrentMultipoolAllocator multipool(&ta);

        // Part A: normal completion on real bdlmt::ThreadPool
        {
            bde_demo::bdlmt_pool_context bde_pool(2, &multipool);
            bde_pool.set_frame_allocator(&multipool);
            auto ex = bde_pool.get_executor();

            std::atomic<int> sum{0};
            std::vector<int> log;
            std::mutex log_mtx;
            bde_demo::legacy_io_op op(log, log_mtx, 77);

            capy::run_async(ex, &multipool, [&sum](int v) noexcept {
                sum.fetch_add(v, std::memory_order_relaxed);
            })(double_value(21));

            bde_demo::submit_legacy_batch(ex, &multipool, op, log, log_mtx, 10, 20);
            bde_pool.join();

            bde_demo::check(sum.load() == 42);
            bde_demo::check(op.completed);
            bde_demo::check(log.size() == 3);
        }

        // Part B: abrupt bdlmt::ThreadPool::shutdown() clears d_queue, destroying
        // the shared_ptr<work_item> box and unwinding queued coroutine chains
        // before joining worker threads.
        std::atomic<int> coro_unwound{0};
        std::atomic<bool> body_ran{false};
        std::mutex gate_mtx;
        std::condition_variable gate_cv;
        bool worker_entered = false;
        bool release_worker = false;
        {
            bde_demo::bdlmt_pool_context abort_pool(1, &multipool);
            abort_pool.set_frame_allocator(&multipool);
            auto ex = abort_pool.get_executor();

            ex.post(bde_demo::make_callback_work(&multipool, [&] {
                std::unique_lock<std::mutex> lk(gate_mtx);
                worker_entered = true;
                gate_cv.notify_all();
                gate_cv.wait(lk, [&] { return release_worker; });
            }));

            {
                std::unique_lock<std::mutex> lk(gate_mtx);
                gate_cv.wait(lk, [&] { return worker_entered; });
            }

            // Queue a C++20 coroutine behind the busy worker, then shut down immediately.
            // bdlmt::ThreadPool::shutdown() pops d_queue first, running ~unwind_probe()
            // which sets release_worker = true so the worker exits cleanly.
            capy::run_async(ex, &multipool)(parked_coro(
                unwind_probe{coro_unwound, gate_mtx, gate_cv, release_worker},
                body_ran));

            abort_pool.stop();
        }

        bde_demo::check(!body_ran.load());
        bde_demo::check(coro_unwound.load() == 1);
    }

    bde_demo::check(ta.numBlocksInUse() == 0);
    bde_demo::check(ta.numAllocations() == ta.numDeallocations());

    std::cout << "[Demo 1b] Real bdlmt::ThreadPool as Capy Executor: "
              << "normal drain + shutdown unwind verified (0 leaked)\n";
}

} // namespace

int main()
{
    test_cpp17_to_capy_strand();
    test_bdlmt_threadpool_as_capy_executor();
    return 0;
}
