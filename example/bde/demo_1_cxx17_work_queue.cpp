//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Demo 1: C++17 Boundary & Unified FIFO work_queue
//
// Proves that precompiled C++17 BDE-style components (compiled without
// <coroutine>) and C++20 Capy coroutines share one FIFO work_queue and
// also demonstrates wrapping a legacy callback thread pool as a Capy Executor.

#include "bde_legacy_tu.hpp"

#include <boost/capy/concept/executor.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/strand.hpp>
#include <boost/capy/ex/thread_pool.hpp>
#include <boost/capy/task.hpp>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <iostream>
#include <mutex>
#include <utility>
#include <vector>

/*
    Implementation overview:
    - bde_legacy_tu.cpp is compiled strictly as C++17 (without <coroutine>)
      and exposes intrusive legacy_io_op and arena-backed callback_work nodes
      over Capy's work_node / executor_ref ABI.
    - Part 1a interleaves C++17 submissions and C++20 task<> coroutines in
      one capy::strand work_queue, guaranteeing FIFO execution without tags.
    - Part 1b wraps a copyable-callable callback_thread_pool as a Capy
      Executor via shared_ptr<work_item> so abrupt stop() destroys queued
      work items and unwinds parked coroutines; the worker-gate state lives
      in an outer scope so ~callback_pool_context() joins the worker before
      gate_mtx and release_worker are destroyed.
*/

namespace capy = boost::capy;

static_assert(capy::Executor<bde_demo::callback_pool_executor>);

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

    explicit unwind_probe(std::atomic<int>& c) noexcept
        : count(&c)
    {
    }

    unwind_probe(unwind_probe&& other) noexcept
        : count(std::exchange(other.count, nullptr))
    {
    }

    unwind_probe(unwind_probe const&) = delete;
    unwind_probe& operator=(unwind_probe const&) = delete;
    unwind_probe& operator=(unwind_probe&&) = delete;

    ~unwind_probe()
    {
        if(count)
            count->fetch_add(1, std::memory_order_relaxed);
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
    std::array<std::byte, 4096> storage{};
    bde_demo::counting_pmr_arena arena(storage.data(), storage.size());

    capy::thread_pool pool(2);
    pool.set_frame_allocator(&arena);
    capy::strand<capy::thread_pool::executor_type> st(pool.get_executor());

    std::vector<int> log;
    std::mutex log_mtx;

    // Intrusive zero-allocation legacy operation living in C++17 code.
    bde_demo::legacy_io_op intrusive_op(log, log_mtx, 202);

    // 1. Submit C++20 coroutine first.
    capy::run_async(st, &arena)(record_coro(log, log_mtx, 100));

    // 2. Submit C++17 batch (callback_work + intrusive legacy_io_op + callback_work)
    //    from the strictly C++17 translation unit into the exact same strand queue.
    bde_demo::submit_legacy_batch(
        st, &arena, intrusive_op, log, log_mtx, 201, 203);

    // 3. Submit another C++20 coroutine after the legacy batch.
    capy::run_async(st, &arena)(record_coro(log, log_mtx, 300));

    pool.join();

    bde_demo::check(intrusive_op.completed);
    bde_demo::check(!intrusive_op.abandoned);
    bde_demo::check(log == std::vector<int>{100, 201, 202, 203, 300});
    bde_demo::check(arena.in_use() == 0);
    bde_demo::check(arena.allocs() == arena.deallocs());
    bde_demo::check(arena.heap_fallbacks() == 0);

    std::cout << "[Demo 1a] Unified FIFO strand: 5 items executed in order, "
              << arena.allocs() << " arena allocs, 0 leaked\n";
}

void test_legacy_pool_as_capy_executor()
{
    std::array<std::byte, 4096> storage{};
    bde_demo::counting_pmr_arena arena(storage.data(), storage.size());

    // Part A: normal completion on callback_pool_context
    {
        bde_demo::callback_pool_context legacy_pool(2);
        legacy_pool.set_frame_allocator(&arena);
        auto ex = legacy_pool.get_executor();

        std::atomic<int> sum{0};
        std::vector<int> log;
        std::mutex log_mtx;
        bde_demo::legacy_io_op op(log, log_mtx, 77);

        capy::run_async(ex, &arena, [&sum](int v) noexcept {
            sum.fetch_add(v, std::memory_order_relaxed);
        })(double_value(21));

        bde_demo::submit_legacy_batch(ex, &arena, op, log, log_mtx, 10, 20);
        legacy_pool.join();

        bde_demo::check(sum.load() == 42);
        bde_demo::check(op.completed);
        bde_demo::check(log.size() == 3);
        bde_demo::check(arena.in_use() == 0);
    }

    // Part B: abrupt shutdown drops queued std::function jobs; shared_ptr<work_item>
    // still invokes ~work_item() -> reset() so queued coroutine chains unwind cleanly.
    // Declare gate state before abort_pool so ~callback_pool_context() joins the
    // worker before gate_mtx, gate_cv, and release_worker are destroyed.
    std::atomic<int> coro_unwound{0};
    std::atomic<bool> body_ran{false};
    std::mutex gate_mtx;
    std::condition_variable gate_cv;
    bool worker_entered = false;
    bool release_worker = false;
    {
        bde_demo::callback_pool_context abort_pool(1);
        abort_pool.set_frame_allocator(&arena);
        auto ex = abort_pool.get_executor();

        ex.post(bde_demo::make_callback_work(&arena, [&] {
            std::unique_lock<std::mutex> lk(gate_mtx);
            worker_entered = true;
            gate_cv.notify_all();
            gate_cv.wait(lk, [&] { return release_worker; });
        }));

        {
            std::unique_lock<std::mutex> lk(gate_mtx);
            gate_cv.wait(lk, [&] { return worker_entered; });
        }

        // Queue a C++20 coroutine behind the busy worker, then stop immediately.
        capy::run_async(ex, &arena)(
            parked_coro(unwind_probe{coro_unwound}, body_ran));

        abort_pool.stop();
        {
            std::lock_guard<std::mutex> lk(gate_mtx);
            release_worker = true;
        }
        gate_cv.notify_all();
    }

    bde_demo::check(!body_ran.load());
    bde_demo::check(coro_unwound.load() == 1);
    bde_demo::check(arena.in_use() == 0);
    bde_demo::check(arena.allocs() == arena.deallocs());

    std::cout << "[Demo 1b] Legacy callback pool as Capy Executor: "
              << "normal drain + abrupt shutdown unwind verified (0 leaked)\n";
}

} // namespace

int main()
{
    test_cpp17_to_capy_strand();
    test_legacy_pool_as_capy_executor();
    return 0;
}
