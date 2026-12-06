//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#include <boost/capy/ex/recycling_memory_resource.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/strand.hpp>
#include <boost/capy/ex/thread_pool.hpp>
#include <boost/capy/ex/work.hpp>
#include <boost/capy/task.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <iomanip>
#include <iostream>
#include <semaphore>
#include <thread>
#include <vector>

using namespace boost::capy;

namespace {

struct count_node : work_node
{
    std::atomic<std::size_t>* remaining = nullptr;
    std::binary_semaphore* done = nullptr;

    static void BOOST_CAPY_CORO_ABI do_resume(frame_cb* p)
    {
        auto* self = static_cast<count_node*>(p);
        if(self->remaining->fetch_sub(1, std::memory_order_acq_rel) == 1)
            self->done->release();
    }

    static void BOOST_CAPY_CORO_ABI do_destroy(frame_cb*) noexcept
    {
    }

    void init(std::atomic<std::size_t>& rem, std::binary_semaphore& sem) noexcept
    {
        resume = &do_resume;
        destroy = &do_destroy;
        next = nullptr;
        remaining = &rem;
        done = &sem;
    }
};

struct hop_node : work_node
{
    thread_pool::executor_type ex;
    std::size_t hops_left = 0;
    std::atomic<std::size_t>* chains_remaining = nullptr;
    std::binary_semaphore* done = nullptr;

    static void BOOST_CAPY_CORO_ABI do_resume(frame_cb* p)
    {
        auto* self = static_cast<hop_node*>(p);
        if(self->hops_left > 0)
        {
            --self->hops_left;
            self->ex.post(work_item{self});
            return;
        }
        if(self->chains_remaining->fetch_sub(1, std::memory_order_acq_rel) == 1)
            self->done->release();
    }

    static void BOOST_CAPY_CORO_ABI do_destroy(frame_cb*) noexcept
    {
    }
};

template<typename F>
void run_mt_benchmark(
    char const* name,
    std::size_t total_ops,
    F&& f)
{
    // Warmup
    f();

    constexpr int trials = 5;
    double best_ns = 1e30;
    for(int t = 0; t < trials; ++t)
    {
        auto start = std::chrono::steady_clock::now();
        f();
        auto end = std::chrono::steady_clock::now();
        auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            end - start).count();
        double per_op = static_cast<double>(ns) / static_cast<double>(total_ops);
        if(per_op < best_ns)
            best_ns = per_op;
    }

    double mops = 1000.0 / best_ns;
    std::cout << std::left << std::setw(44) << name
              << std::right << std::setw(10) << std::fixed << std::setprecision(1)
              << best_ns << " ns/op"
              << std::setw(10) << std::setprecision(2)
              << mops << " Mops/s\n";
}

void bench_strand_fan_in(
    std::size_t num_workers,
    std::size_t num_producers,
    std::size_t ops_per_producer)
{
    std::size_t const total_ops = num_producers * ops_per_producer;
    std::vector<count_node> nodes(total_ops);

    thread_pool pool(num_workers);
    auto ex = pool.get_executor();
    strand<thread_pool::executor_type> s(ex);

    std::string label =
        "strand fan-in (" + std::to_string(num_producers) + "p -> 1s / " +
        std::to_string(num_workers) + "w)";

    run_mt_benchmark(label.c_str(), total_ops, [&] {
        std::atomic<std::size_t> remaining{total_ops};
        std::binary_semaphore done{0};
        for(auto& n : nodes)
            n.init(remaining, done);

        std::atomic<bool> start{false};
        std::vector<std::thread> producers;
        producers.reserve(num_producers);
        for(std::size_t p = 0; p < num_producers; ++p)
        {
            std::size_t begin = p * ops_per_producer;
            std::size_t end = begin + ops_per_producer;
            producers.emplace_back([&, begin, end] {
                while(!start.load(std::memory_order_acquire))
                {
                }
                for(std::size_t i = begin; i < end; ++i)
                    s.post(work_item{&nodes[i]});
            });
        }

        start.store(true, std::memory_order_release);
        done.acquire();
        for(auto& t : producers)
            t.join();
    });
}

void bench_many_strands(
    std::size_t num_workers,
    std::size_t num_producers,
    std::size_t num_strands,
    std::size_t ops_per_producer)
{
    std::size_t const total_ops = num_producers * ops_per_producer;
    std::vector<count_node> nodes(total_ops);

    thread_pool pool(num_workers);
    auto ex = pool.get_executor();
    std::vector<strand<thread_pool::executor_type>> strands;
    strands.reserve(num_strands);
    for(std::size_t i = 0; i < num_strands; ++i)
        strands.emplace_back(ex);

    std::string label =
        "many strands (" + std::to_string(num_strands) + "s, " +
        std::to_string(num_producers) + "p / " +
        std::to_string(num_workers) + "w)";

    run_mt_benchmark(label.c_str(), total_ops, [&] {
        std::atomic<std::size_t> remaining{total_ops};
        std::binary_semaphore done{0};
        for(auto& n : nodes)
            n.init(remaining, done);

        std::atomic<bool> start{false};
        std::vector<std::thread> producers;
        producers.reserve(num_producers);
        for(std::size_t p = 0; p < num_producers; ++p)
        {
            std::size_t begin = p * ops_per_producer;
            std::size_t end = begin + ops_per_producer;
            producers.emplace_back([&, p, begin, end] {
                while(!start.load(std::memory_order_acquire))
                {
                }
                std::size_t idx = p;
                for(std::size_t i = begin; i < end; ++i)
                {
                    strands[idx % num_strands].post(work_item{&nodes[i]});
                    ++idx;
                }
            });
        }

        start.store(true, std::memory_order_release);
        done.acquire();
        for(auto& t : producers)
            t.join();
    });
}

void bench_pool_handoff(
    std::size_t num_workers,
    std::size_t num_producers,
    std::size_t ops_per_producer)
{
    std::size_t const total_ops = num_producers * ops_per_producer;
    std::vector<count_node> nodes(total_ops);

    thread_pool pool(num_workers);
    auto ex = pool.get_executor();

    std::string label =
        "pool post handoff (" + std::to_string(num_producers) + "p -> " +
        std::to_string(num_workers) + "w)";

    run_mt_benchmark(label.c_str(), total_ops, [&] {
        std::atomic<std::size_t> remaining{total_ops};
        std::binary_semaphore done{0};
        for(auto& n : nodes)
            n.init(remaining, done);

        std::atomic<bool> start{false};
        std::vector<std::thread> producers;
        producers.reserve(num_producers);
        for(std::size_t p = 0; p < num_producers; ++p)
        {
            std::size_t begin = p * ops_per_producer;
            std::size_t end = begin + ops_per_producer;
            producers.emplace_back([&, begin, end] {
                while(!start.load(std::memory_order_acquire))
                {
                }
                for(std::size_t i = begin; i < end; ++i)
                    ex.post(work_item{&nodes[i]});
            });
        }

        start.store(true, std::memory_order_release);
        done.acquire();
        for(auto& t : producers)
            t.join();
    });
}

void bench_pool_worker_ping_pong(
    std::size_t num_workers,
    std::size_t num_chains,
    std::size_t hops_per_chain)
{
    std::size_t const total_hops = num_chains * hops_per_chain;
    std::vector<hop_node> nodes(num_chains);

    thread_pool pool(num_workers);
    auto ex = pool.get_executor();

    std::string label =
        "pool worker ping-pong (" + std::to_string(num_chains) + "c / " +
        std::to_string(num_workers) + "w)";

    run_mt_benchmark(label.c_str(), total_hops, [&] {
        std::atomic<std::size_t> remaining{num_chains};
        std::binary_semaphore done{0};
        for(auto& n : nodes)
        {
            n.resume = &hop_node::do_resume;
            n.destroy = &hop_node::do_destroy;
            n.next = nullptr;
            n.ex = ex;
            n.hops_left = hops_per_chain - 1;
            n.chains_remaining = &remaining;
            n.done = &done;
        }
        for(auto& n : nodes)
            ex.post(work_item{&n});
        done.acquire();
    });
}

task<void> mt_coro_hop(
    strand<thread_pool::executor_type> s,
    std::size_t& counter)
{
    (void)s;
    ++counter;
    co_return;
}

void bench_pool_run_async_strands(
    std::size_t num_workers,
    std::size_t num_strands,
    std::size_t tasks_per_strand)
{
    std::size_t const total_tasks = num_strands * tasks_per_strand;

    std::string label =
        "run_async on " + std::to_string(num_strands) + " strands (" +
        std::to_string(num_workers) + "w)";

    run_mt_benchmark(label.c_str(), total_tasks, [&] {
        thread_pool pool(num_workers);
        pool.set_frame_allocator(get_recycling_memory_resource());
        auto ex = pool.get_executor();

        std::vector<strand<thread_pool::executor_type>> strands;
        strands.reserve(num_strands);
        for(std::size_t i = 0; i < num_strands; ++i)
            strands.emplace_back(ex);

        std::vector<std::size_t> counts(num_strands, 0);
        for(std::size_t k = 0; k < tasks_per_strand; ++k)
            for(std::size_t i = 0; i < num_strands; ++i)
                run_async(strands[i])(mt_coro_hop(strands[i], counts[i]));

        pool.join();
    });
}

} // namespace

int main()
{
    std::cout << "=== multi-threaded strand benchmarks ===\n\n";

    bench_strand_fan_in(4, 1, 200000);
    bench_strand_fan_in(4, 4, 50000);
    bench_many_strands(4, 4, 256, 50000);

    std::cout << "\n=== multi-threaded thread_pool benchmarks ===\n\n";

    bench_pool_handoff(4, 1, 200000);
    bench_pool_handoff(4, 4, 50000);
    bench_pool_worker_ping_pong(4, 4, 50000);
    bench_pool_worker_ping_pong(4, 64, 4000);
    bench_pool_run_async_strands(4, 64, 500);

    std::cout << "\nDone.\n";
    return 0;
}
