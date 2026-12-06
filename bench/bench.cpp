//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#include <boost/capy/concept/execution_context.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/run.hpp>
#include <boost/capy/ex/strand.hpp>
#include <boost/capy/task.hpp>

#include <chrono>
#include <cstdint>
#include <iostream>
#include <iomanip>
#include <memory>

using namespace boost::capy;

//-----------------------------------------------
//
// Bench Execution Context
//
// A minimal execution context for benchmarking.
//
//-----------------------------------------------

class bench_io_context : public execution_context
{
public:
    class executor_type;

    ~bench_io_context()
    {
        shutdown();
        destroy();
    }

    executor_type
    get_executor() noexcept;
};

//-----------------------------------------------
//
// Bench Executor
//
// A minimal executor that satisfies the capy
// Executor concept. Dispatches inline for
// benchmarking pure coroutine overhead.
//
//-----------------------------------------------

class bench_io_context::executor_type
{
    bench_io_context* ctx_;

public:
    explicit executor_type(bench_io_context& ctx) noexcept
        : ctx_(&ctx)
    {
    }

    bench_io_context& context() const noexcept
    {
        return *ctx_;
    }

    bool operator==(executor_type const& other) const noexcept
    {
        return ctx_ == other.ctx_;
    }

    void on_work_started() const noexcept
    {
    }

    void on_work_finished() const noexcept
    {
    }

    std::coroutine_handle<> dispatch(coro_chain&& c) const
    {
        return c.release_handle();
    }

    void post(work_item&& c) const
    {
        c.resume();
    }

    void defer(std::coroutine_handle<> h) const
    {
        h.resume();
    }
};

inline bench_io_context::executor_type
bench_io_context::get_executor() noexcept
{
    return executor_type(*this);
}

static_assert(Executor<bench_io_context::executor_type>);
static_assert(ExecutionContext<bench_io_context>);

//-----------------------------------------------
//
// Foreign Awaitable
//
// Simulates awaiting a foreign context (e.g.,
// CPU-bound work on another thread pool).
//
//-----------------------------------------------

struct foreign_awaitable
{
    bool await_ready() const noexcept { return true; }

    template<typename Promise>
    void await_suspend(std::coroutine_handle<Promise>) const noexcept
    {
    }

    void await_resume() const noexcept
    {
    }

    // ContextAwaitable protocol
    std::coroutine_handle<> await_suspend(std::coroutine_handle<> h, await_context const*) const
    {
        return h;
    }
};

//-----------------------------------------------
//
// Depth 1 Benchmarks
//
// Flow: c -> (return)
// Single coroutine, no I/O
//
//-----------------------------------------------

task<int> depth1()
{
    co_return 42;
}

//-----------------------------------------------
//
// Depth 2 Benchmarks
//
// Flow: c1 -> c2
// Two coroutines, executor inherited
//
//-----------------------------------------------

task<int> depth2()
{
    co_return co_await depth1();
}

//-----------------------------------------------
//
// Depth 3 Benchmarks
//
// Flow: c1 -> c2 -> c3
// Three coroutines, executor inherited
//
//-----------------------------------------------

task<int> depth3()
{
    co_return co_await depth2();
}

//-----------------------------------------------
//
// Depth 4 Benchmarks
//
// Flow: c1 -> c2 -> c3 -> c4
// Four coroutines, executor inherited
//
//-----------------------------------------------

task<int> depth4()
{
    co_return co_await depth3();
}

//-----------------------------------------------
//
// Executor Switching with Foreign Awaitable
//
// Flow: !c1 -> c2 -> !c3 -> c4
//                    |
//                    f
//
// c1 on ex1, c2 inherits ex1
// c3 switches to ex2 via run_on, awaits foreign f
// c4 inherits ex2
//
//-----------------------------------------------

task<int> switch_c4()
{
    co_return 42;
}

template<typename D>
task<int> switch_c3(D /*ex2*/, foreign_awaitable& f)
{
    co_await f;                     // foreign context
    co_return co_await switch_c4();
}

template<typename D>
task<int> switch_c2(D ex2, foreign_awaitable& f)
{
    co_return co_await run(ex2)(switch_c3(ex2, f));
}

template<typename D>
task<int> switch_c1(D ex2, foreign_awaitable& f)
{
    co_return co_await switch_c2(ex2, f);
}

//-----------------------------------------------
//
// Queuing Benchmark Context / Work Node
//
//-----------------------------------------------

class queuing_bench_context : public execution_context
{
public:
    work_queue queue;

    class executor_type;

    ~queuing_bench_context()
    {
        shutdown();
        queue.clear();
        destroy();
    }

    executor_type
    get_executor() noexcept;
};

class queuing_bench_context::executor_type
{
    queuing_bench_context* ctx_;

public:
    explicit executor_type(queuing_bench_context& ctx) noexcept
        : ctx_(&ctx)
    {
    }

    queuing_bench_context& context() const noexcept
    {
        return *ctx_;
    }

    bool operator==(executor_type const& other) const noexcept
    {
        return ctx_ == other.ctx_;
    }

    void on_work_started() const noexcept {}
    void on_work_finished() const noexcept {}

    std::coroutine_handle<> dispatch(coro_chain&& c) const
    {
        ctx_->queue.push(std::move(c));
        return std::noop_coroutine();
    }

    void post(work_item&& w) const
    {
        ctx_->queue.push(std::move(w));
    }
};

inline queuing_bench_context::executor_type
queuing_bench_context::get_executor() noexcept
{
    return executor_type(*this);
}

struct bench_work_node : work_node
{
    std::size_t count = 0;

    static void BOOST_CAPY_CORO_ABI do_resume(frame_cb* p)
    {
        ++static_cast<bench_work_node*>(p)->count;
    }

    static void BOOST_CAPY_CORO_ABI do_destroy(frame_cb*) noexcept
    {
    }

    bench_work_node() noexcept
    {
        resume = &do_resume;
        destroy = &do_destroy;
        next = nullptr;
    }
};

//-----------------------------------------------
//
// Benchmark Harness
//
//-----------------------------------------------

template<typename F>
void run_benchmark(
    char const* name,
    std::size_t iterations,
    F&& f)
{
    // A full-length warmup lets the core reach its steady clock;
    // a short one leaves the first benchmark measuring the ramp
    for(std::size_t i = 0; i < iterations; ++i)
        f();

    auto start = std::chrono::high_resolution_clock::now();

    for(std::size_t i = 0; i < iterations; ++i)
        f();

    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start);
    auto per_op = duration.count() / static_cast<double>(iterations);

    std::cout << std::left << std::setw(40) << name
              << std::right << std::setw(10) << std::fixed << std::setprecision(1)
              << per_op << " ns/op\n";
}

int main()
{
    constexpr std::size_t iterations = 1000000;

    bench_io_context ctx1;
    bench_io_context ctx2;

    auto ex1 = ctx1.get_executor();
    auto ex2 = ctx2.get_executor();

    strand<bench_io_context::executor_type> strand1(ex1);
    strand<bench_io_context::executor_type> strand2(ex2);

    foreign_awaitable foreign;

    std::cout << "=== run_async depth benchmarks ===\n\n";

    //-----------------------------------------------
    // Flow: c -> (return)
    //-----------------------------------------------
    run_benchmark("run_async depth=1", iterations, [&]{
        int result = 0;
        run_async(ex1, [&](int v){ result = v; })(depth1());
        (void)result;
    });

    //-----------------------------------------------
    // Flow: c1 -> c2
    //-----------------------------------------------
    run_benchmark("run_async depth=2", iterations, [&]{
        int result = 0;
        run_async(ex1, [&](int v){ result = v; })(depth2());
        (void)result;
    });

    //-----------------------------------------------
    // Flow: c1 -> c2 -> c3
    //-----------------------------------------------
    run_benchmark("run_async depth=3", iterations, [&]{
        int result = 0;
        run_async(ex1, [&](int v){ result = v; })(depth3());
        (void)result;
    });

    //-----------------------------------------------
    // Flow: c1 -> c2 -> c3 -> c4
    //-----------------------------------------------
    run_benchmark("run_async depth=4", iterations, [&]{
        int result = 0;
        run_async(ex1, [&](int v){ result = v; })(depth4());
        (void)result;
    });

    std::cout << "\n=== strand run_async benchmarks ===\n\n";

    //-----------------------------------------------
    // Flow: c -> (return) via strand
    //-----------------------------------------------
    run_benchmark("strand run_async depth=1", iterations, [&]{
        int result = 0;
        run_async(strand1, [&](int v){ result = v; })(depth1());
        (void)result;
    });

    //-----------------------------------------------
    // Flow: c1 -> c2 -> c3 -> c4 via strand
    //-----------------------------------------------
    run_benchmark("strand run_async depth=4", iterations, [&]{
        int result = 0;
        run_async(strand1, [&](int v){ result = v; })(depth4());
        (void)result;
    });

    std::cout << "\n=== run benchmarks ===\n\n";

    //-----------------------------------------------
    // Flow: !c1 -> c2 -> !c3 -> c4
    //                    |
    //                    f
    //-----------------------------------------------
    run_benchmark("run executor switch + foreign", iterations, [&]{
        int result = 0;
        run_async(ex1, [&](int v){ result = v; })(switch_c1(ex2, foreign));
        (void)result;
    });

    //-----------------------------------------------
    // Flow: !c1 -> c2 -> !c3 -> c4 via strands
    //                    |
    //                    f
    //-----------------------------------------------
    run_benchmark("run strand switch + foreign", iterations, [&]{
        int result = 0;
        run_async(strand1, [&](int v){ result = v; })(switch_c1(strand2, foreign));
        (void)result;
    });

    std::cout << "\n=== run_async isolation benchmarks ===\n\n";

    run_benchmark("run_async depth=1 (recycling)", iterations, [&]{
        int result = 0;
        run_async(ex1, [&](int v){ result = v; })(depth1());
        volatile int sink = result;
        (void)sink;
    });

    run_benchmark("run_async depth=1 (std::allocator)", iterations, [&]{
        int result = 0;
        run_async(ex1, std::allocator<std::byte>{},
            [&](int v){ result = v; })(depth1());
        volatile int sink = result;
        (void)sink;
    });

    std::cout << "\n=== strand microbenchmarks ===\n\n";

    // In-strand dispatch() fast path inside a running strand coroutine
    run_async(strand1)([&]() -> task<void> {
        chain_state st;
        st.bind_root(std::noop_coroutine());
        std::uintptr_t sink = 0;
        run_benchmark("strand dispatch() (in-strand)", iterations, [&]{
            st.arm_root();
            auto h = strand1.dispatch(coro_chain::from_address(&st));
            sink += reinterpret_cast<std::uintptr_t>(h.address());
        });
        volatile std::uintptr_t vsink = sink;
        (void)vsink;
        co_return;
    }());

    // Baseline inline dispatch() on raw bench_io_context executor
    {
        chain_state st;
        st.bind_root(std::noop_coroutine());
        std::uintptr_t sink = 0;
        run_benchmark("executor dispatch() (inline)", iterations, [&]{
            st.arm_root();
            auto h = ex1.dispatch(coro_chain::from_address(&st));
            sink += reinterpret_cast<std::uintptr_t>(h.address());
        });
        volatile std::uintptr_t vsink = sink;
        (void)vsink;
    }

    // Uncontended strand::post() + inline drain (no run_async overhead)
    {
        bench_work_node node;
        run_benchmark("strand::post() + drain (uncontended)", iterations, [&]{
            strand1.post(work_item{&node});
        });
        volatile std::size_t vsink = node.count;
        (void)vsink;
    }

    // Queued batch of K=64 items posted to a locked strand + drained
    {
        constexpr std::size_t batch = 64;
        queuing_bench_context qctx;
        auto qex = qctx.get_executor();
        strand<queuing_bench_context::executor_type> qstrand(qex);
        bench_work_node nodes[batch];
        std::size_t const batch_iters = iterations / batch;

        // Warmup
        for(std::size_t i = 0; i < batch_iters; ++i)
        {
            for(std::size_t k = 0; k < batch; ++k)
                qstrand.post(work_item{&nodes[k]});
            while(auto w = qctx.queue.pop())
                w.resume();
        }
        auto start = std::chrono::high_resolution_clock::now();
        for(std::size_t i = 0; i < batch_iters; ++i)
        {
            for(std::size_t k = 0; k < batch; ++k)
                qstrand.post(work_item{&nodes[k]});
            while(auto w = qctx.queue.pop())
                w.resume();
        }
        auto end = std::chrono::high_resolution_clock::now();
        auto duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start);
        auto per_op = duration.count() / static_cast<double>(batch_iters * batch);
        std::cout << std::left << std::setw(40) << "strand::post() + drain (64-batch)"
                  << std::right << std::setw(10) << std::fixed << std::setprecision(1)
                  << per_op << " ns/op\n";
    }

    // strand construction + destruction
    {
        std::size_t matches = 0;
        run_benchmark("strand construct + destroy", iterations, [&]{
            strand<bench_io_context::executor_type> s(ex1);
            matches += (s == strand1) ? 1 : 0;
        });
        volatile std::size_t vsink = matches;
        (void)vsink;
    }

    std::cout << "\nDone.\n";
    return 0;
}
