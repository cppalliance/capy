//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Demo 3: Real BDE Arena Propagation & Mid-Flight Teardown
//
// Part A proves that task<T> stays 8 bytes with zero Allocator/Env template
// parameters while run_async(..., &arena) and co_await run(&sub_arena)(...)
// steer coroutine frames through real bdlma::BufferedSequentialAllocator and
// bslma::TestAllocator instances.
// Part B suspends root -> a -> b -> c on test::stream::read_some() and tears
// down the execution context mid-flight, verifying innermost-first RAII
// destruction (c, b, a, handler) and zero leaked blocks in bslma::TestAllocator.

#include "bde_legacy_tu.hpp"

#include <boost/capy/buffers.hpp>
#include <boost/capy/concept/executor.hpp>
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/recycling_memory_resource.hpp>
#include <boost/capy/ex/run.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/this_coro.hpp>
#include <boost/capy/ex/thread_pool.hpp>
#include <boost/capy/ex/work.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/test/stream.hpp>

#include <bdlma_bufferedsequentialallocator.h>
#include <bslma_testallocator.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <exception>
#include <iostream>
#include <memory_resource>
#include <string>
#include <thread>
#include <utility>
#include <vector>

/*
    Implementation overview:
    - Part 3a verifies that capy::task<T> stays 8 bytes without encoding any
      allocator or environment in its type, while run_async(..., &arena) and
      co_await run(&sub_arena)(...) steer frame allocations via TLS using
      real BDE allocators (bdlma::BufferedSequentialAllocator + bslma::TestAllocator).
      Steady-state recycling runs on single-threaded loop_context so frames are
      allocated and freed in the same thread's TLS recycling pool.
    - Part 3b suspends a 3-level task chain on test::stream::read_some().
      Destroying the peer wakes the read and posts coro_chain into loop's
      work_queue; loop_context::~loop_context() calls shutdown() before
      queue_.clear() so chain_state::abandon() destroys root_ in place
      innermost-first (c, b, a, handler) with zero leaked blocks.
*/

namespace capy = boost::capy;
namespace bslma = BloombergLP::bslma;
namespace bdlma = BloombergLP::bdlma;

// Logical-vs-physical separation: task<T> encodes neither Allocator nor Environment.
static_assert(sizeof(capy::task<int>) == sizeof(void*));
static_assert(sizeof(capy::task<void>) == sizeof(void*));

namespace {

// Single-threaded work_queue loop for deterministic mid-flight test::stream teardown.
class loop_context : public capy::execution_context
{
    capy::work_queue queue_;
    std::thread::id owner_{};

public:
    class executor_type;

    loop_context()
        : execution_context(this)
    {
    }

    ~loop_context()
    {
        owner_ = {};
        shutdown();
        queue_.clear();
        destroy();
        queue_.clear();
    }

    loop_context(loop_context const&) = delete;
    loop_context& operator=(loop_context const&) = delete;

    void run()
    {
        owner_ = std::this_thread::get_id();
        while(auto item = queue_.pop())
            item.resume();
        owner_ = {};
    }

    bool running_in_this_thread() const noexcept
    {
        return std::this_thread::get_id() == owner_;
    }

    void enqueue(capy::work_item&& w)
    {
        if(is_shutdown())
        {
            w.reset();
            return;
        }
        queue_.push(std::move(w));
    }

    executor_type get_executor() noexcept;
};

class loop_context::executor_type
{
    friend class loop_context;
    loop_context* ctx_ = nullptr;

    explicit executor_type(loop_context& ctx) noexcept
        : ctx_(&ctx)
    {
    }

public:
    executor_type() = default;

    capy::execution_context& context() const noexcept
    {
        return *ctx_;
    }

    void on_work_started() const noexcept {}
    void on_work_finished() const noexcept {}

    std::coroutine_handle<> dispatch(capy::coro_chain&& c) const
    {
        if(ctx_->running_in_this_thread())
            return c.release_handle();
        post(std::move(c));
        return std::noop_coroutine();
    }

    void post(capy::work_item&& w) const
    {
        ctx_->enqueue(std::move(w));
    }

    bool operator==(executor_type const& other) const noexcept
    {
        return ctx_ == other.ctx_;
    }
};

inline loop_context::executor_type
loop_context::get_executor() noexcept
{
    return executor_type{*this};
}

static_assert(capy::Executor<loop_context::executor_type>);

// ---------------- Part A: Arena Propagation ----------------

capy::task<int> leaf_c(std::pmr::memory_resource* expected)
{
    auto* cur = co_await capy::this_coro::frame_allocator;
    bde_demo::check(cur == expected);
    co_return 7;
}

capy::task<int> middle_b(std::pmr::memory_resource* expected)
{
    auto* cur = co_await capy::this_coro::frame_allocator;
    bde_demo::check(cur == expected);
    int v = co_await leaf_c(expected);
    co_return v * 3;
}

capy::task<int> outer_a(
    std::pmr::memory_resource* outer_expected,
    std::pmr::memory_resource* inner_arena)
{
    auto* cur = co_await capy::this_coro::frame_allocator;
    bde_demo::check(cur == outer_expected);

    // Override frame allocator for the inner subtree without changing task<int>.
    int v = co_await capy::run(inner_arena)(middle_b(inner_arena));

    // Caller's frame allocator is restored automatically after co_await run(...).
    auto* restored = co_await capy::this_coro::frame_allocator;
    bde_demo::check(restored == outer_expected);
    co_return v + 1;
}

void test_arena_propagation()
{
    alignas(std::max_align_t) char outer_buf[4096]{};
    bslma::TestAllocator ta_outer_backing("demo3a-outer-backing", false);
    bdlma::BufferedSequentialAllocator arena(
        outer_buf, sizeof(outer_buf), &ta_outer_backing);
    bslma::TestAllocator sub_arena("demo3a-sub", false);

    capy::thread_pool pool(1);
    auto ex = pool.get_executor();

    std::atomic<int> result{0};
    capy::run_async(ex, &arena, [&result](int v) noexcept {
        result.store(v, std::memory_order_relaxed);
    })(outer_a(&arena, &sub_arena));

    pool.join();

    bde_demo::check(result.load() == 22);
    // All outer frames fit in the 4 KB stack buffer: zero backing allocations.
    bde_demo::check(ta_outer_backing.numAllocations() == 0);

    // sub_arena (bslma::TestAllocator): run wrapper + middle_b + leaf_c (>= 2 allocs)
    bde_demo::check(sub_arena.numAllocations() >= 2);
    bde_demo::check(sub_arena.numBlocksInUse() == 0);
    bde_demo::check(sub_arena.numAllocations() == sub_arena.numDeallocations());

    // Warmup + steady-state with Capy's recycling_memory_resource on one thread
    // so freed frames stay in the calling thread's TLS recycling pool.
    auto* rmr = capy::get_recycling_memory_resource();
    int steady_sum = 0;
    loop_context recycle_loop;
    auto rex = recycle_loop.get_executor();
    for(int i = 0; i < 64; ++i)
    {
        capy::run_async(rex, rmr, [&steady_sum](int v) noexcept {
            steady_sum += v;
        })(leaf_c(rmr));
        recycle_loop.run();
    }
    bde_demo::check(steady_sum == 64 * 7);

    std::cout << "[Demo 3a] sizeof(task<int>)=" << sizeof(capy::task<int>)
              << "B, bdlma::BufferedSequentialAllocator overflow="
              << ta_outer_backing.numAllocations()
              << ", sub-arena (bslma::TestAllocator) allocs="
              << sub_arena.numAllocations()
              << " (peak=" << sub_arena.numBytesMax() << "B), 0 leaked\n";
}

// ---------------- Part B: Innermost-First Mid-Flight Teardown ----------------

struct raii_note
{
    std::vector<std::string>* log = nullptr;
    char const* label = nullptr;

    raii_note(std::vector<std::string>& l, char const* w) noexcept
        : log(&l)
        , label(w)
    {
    }

    raii_note(raii_note&& other) noexcept
        : log(std::exchange(other.log, nullptr))
        , label(other.label)
    {
    }

    raii_note(raii_note const&) = delete;
    raii_note& operator=(raii_note const&) = delete;
    raii_note& operator=(raii_note&&) = delete;

    ~raii_note()
    {
        if(log)
            log->emplace_back(label);
    }
};

capy::task<void> teardown_c(
    raii_note param,
    capy::test::stream& s,
    std::vector<std::string>& log)
{
    (void)param;
    raii_note local(log, "c local");
    std::array<char, 16> buf{};
    auto [ec, n] = co_await s.read_some(
        capy::mutable_buffer(buf.data(), buf.size()));
    (void)ec;
    (void)n;
}

capy::task<void> teardown_b(
    raii_note param,
    capy::test::stream& s,
    std::vector<std::string>& log)
{
    (void)param;
    raii_note local(log, "b local");
    co_await teardown_c(raii_note(log, "c param"), s, log);
}

capy::task<void> teardown_a(
    raii_note param,
    capy::test::stream& s,
    std::vector<std::string>& log)
{
    (void)param;
    raii_note local(log, "a local");
    co_await teardown_b(raii_note(log, "b param"), s, log);
}

void test_midflight_teardown()
{
    bslma::TestAllocator ta_unwind("demo3b-unwind", false);
    std::vector<std::string> log;
    bool completion_called = false;

    {
        auto [client, peer] = capy::test::make_stream_pair();
        {
            loop_context loop;
            auto ex = loop.get_executor();

            capy::run_async(
                ex,
                &ta_unwind,
                [h = raii_note(log, "handler"), &completion_called]() noexcept {
                    (void)h;
                    completion_called = true;
                },
                [](std::exception_ptr) noexcept {
                    bde_demo::check(false);
                })(teardown_a(raii_note(log, "a param"), client, log));

            // Run until root -> a -> b -> c suspends at client.read_some().
            loop.run();
            bde_demo::check(ta_unwind.numBlocksInUse() > 0);
            bde_demo::check(!completion_called);

            // Dropping peer wakes client and posts the parked coro_chain
            // into loop's work_queue; destroying loop tears down mid-flight.
            {
                auto drop_peer = std::move(peer);
            }
        }
    }

    bde_demo::check(!completion_called);
    std::vector<std::string> const expected{
        "c local",
        "c param",
        "b local",
        "b param",
        "a local",
        "a param",
        "handler"
    };
    bde_demo::check(log == expected);
    bde_demo::check(ta_unwind.numBlocksInUse() == 0);
    bde_demo::check(ta_unwind.numAllocations() == ta_unwind.numDeallocations());

    std::cout << "[Demo 3b] Mid-flight teardown of root->a->b->c (real bslma::TestAllocator): "
              << "destroyed strictly innermost-first (" << log.size()
              << " guards), 0 leaked\n";
}

} // namespace

int main()
{
    test_arena_propagation();
    test_midflight_teardown();
    return 0;
}
