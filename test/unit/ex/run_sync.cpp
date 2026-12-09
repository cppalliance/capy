//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/ex/run_sync.hpp>

#include <boost/capy/buffers/make_buffer.hpp>
#include <boost/capy/concept/execution_context.hpp>
#include <boost/capy/concept/executor.hpp>
#include <boost/capy/error.hpp>
#include <boost/capy/ex/any_executor.hpp>
#include <boost/capy/ex/async_mutex.hpp>
#include <boost/capy/ex/executor_ref.hpp>
#include <boost/capy/ex/immediate.hpp>
#include <boost/capy/ex/run.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/strand.hpp>
#include <boost/capy/ex/this_coro.hpp>
#include <boost/capy/ex/thread_pool.hpp>
#include <boost/capy/io/any_read_stream.hpp>
#include <boost/capy/io/any_write_stream.hpp>
#include <boost/capy/io/read.hpp>
#include <boost/capy/io/write.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/test/read_stream.hpp>
#include <boost/capy/when_all.hpp>

#include "test/unit/custom_task.hpp"
#include "test/unit/death_test.hpp"
#include "test/unit/test_helpers.hpp"

#include <cstdint>
#include <cstring>
#include <memory>
#include <memory_resource>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

// GCC gives false positive -Wmaybe-uninitialized on structured bindings
// via the tuple protocol inside coroutine frames.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif

namespace boost {
namespace capy {

static_assert(ExecutionContext<sync_context>);
static_assert(Executor<sync_executor>);

namespace {

struct test_sync_node : work_node
{
    int resumed = 0;
    int destroyed = 0;

    static void do_resume(work_node* p)
    {
        ++static_cast<test_sync_node*>(p)->resumed;
    }

    static void do_destroy(work_node* p) noexcept
    {
        ++static_cast<test_sync_node*>(p)->destroyed;
    }

    test_sync_node() noexcept
        : work_node{&do_resume, &do_destroy, nullptr}
    {
    }
};

struct sync_string_writer
{
    std::string* out_;

    template<ConstBufferSequence CB>
    immediate<results<std::size_t>>
    write_some(CB const& buffers)
    {
        std::size_t total = 0;
        auto const end = buffer_sequence_end(buffers);
        for(auto it = buffer_sequence_begin(buffers); it != end; ++it)
        {
            const_buffer b(*it);
            out_->append(static_cast<char const*>(b.data()), b.size());
            total += b.size();
        }
        return ready(total);
    }
};

struct sync_string_reader
{
    std::string_view src_;
    std::size_t pos_ = 0;

    template<MutableBufferSequence MB>
    immediate<results<std::size_t>>
    read_some(MB const& buffers)
    {
        if(buffers_empty(buffers))
            return ready(std::size_t{0});
        if(pos_ >= src_.size())
            return ready(error::eof, std::size_t{0});
        auto avail = make_buffer(src_.data() + pos_, src_.size() - pos_);
        std::size_t const n = buffer_copy(buffers, avail);
        pos_ += n;
        return ready(n);
    }
};

struct async_probe_op
{
    std::error_code ec_{};

    bool await_ready() const noexcept
    {
        return false;
    }

    std::coroutine_handle<>
    await_suspend(
        std::coroutine_handle<> h,
        await_context const* env) noexcept
    {
        if(env->executor.context().target<sync_context>() != nullptr)
        {
            ec_ = error::async_not_supported;
            return h;
        }
        return h;
    }

    results<> await_resume() const noexcept
    {
        return {ec_};
    }
};

} // namespace

struct run_sync_test
{
    void
    testSyncContextAndExecutor()
    {
        auto& singleton = get_sync_context();
        BOOST_TEST(&singleton == &get_sync_context());
        BOOST_TEST(singleton.target<sync_context>() == &singleton);
        BOOST_TEST(singleton.target<test_io_context>() == nullptr);
        BOOST_TEST(singleton.get_frame_allocator() ==
            get_recycling_memory_resource());

        sync_context local_ctx;
        BOOST_TEST(local_ctx.target<sync_context>() == &local_ctx);

        sync_executor ex1 = singleton.get_executor();
        sync_executor ex2 = local_ctx.get_executor();
        sync_executor null_ex;
        BOOST_TEST(ex1.running_in_this_thread());
        BOOST_TEST(!null_ex.running_in_this_thread());
        BOOST_TEST(ex1 == singleton.get_executor());
        BOOST_TEST(!(ex1 == ex2));
        BOOST_TEST(!(ex1 == null_ex));
        BOOST_TEST(&ex1.context() == &singleton);

        ex1.on_work_started();
        ex1.on_work_finished();

        // Empty chain dispatches to noop_coroutine
        coro_chain empty_chain;
        BOOST_TEST(ex1.dispatch(std::move(empty_chain)) ==
            std::noop_coroutine());

        // Non-empty chain releases leaf handle inline on bound thread
        auto dummy = []() -> task<void> { co_return; }();
        root_chain_holder holder;
        auto c = holder.bind(dummy.handle());
        auto released = ex1.dispatch(std::move(c));
        BOOST_TEST(released == dummy.handle());
        BOOST_TEST(!c);

        // Cross-thread dispatch throws async_not_supported and leaves chain intact
        {
            auto cross_dummy = []() -> task<void> { co_return; }();
            root_chain_holder cross_holder;
            auto cross_chain = cross_holder.bind(cross_dummy.handle());
            bool cross_running = true;
            bool cross_caught = false;
            std::thread worker([&] {
                cross_running = ex1.running_in_this_thread();
                try
                {
                    (void)ex1.dispatch(std::move(cross_chain));
                }
                catch(std::system_error const& e)
                {
                    cross_caught =
                        (e.code() == std::errc::operation_not_supported) &&
                        (e.code() == std::errc::not_supported);
                }
            });
            worker.join();
            BOOST_TEST(!cross_running);
            BOOST_TEST(cross_caught);
            BOOST_TEST(static_cast<bool>(cross_chain));
            std::ignore = cross_chain.release_handle();
        }

        // Shutdown contract: post and dispatch discard work without throwing
        {
            struct shutdown_service : execution_context::service
            {
                sync_executor ex_;
                test_sync_node* node_;
                int* frame_destroyed_;
                bool post_threw_ = false;
                bool dispatch_threw_ = false;
                bool dispatch_was_noop_ = false;

                shutdown_service(
                    execution_context& ctx,
                    test_sync_node& node,
                    int& frame_destroyed)
                    : ex_(static_cast<sync_context&>(ctx).get_executor())
                    , node_(&node)
                    , frame_destroyed_(&frame_destroyed)
                {
                }

                void shutdown() override
                {
                    try
                    {
                        ex_.post(work_item(node_));
                    }
                    catch(...)
                    {
                        post_threw_ = true;
                    }

                    auto unstarted = [](destroy_count_t) -> task<void> {
                        co_return;
                    }(destroy_count_t(*frame_destroyed_));
                    auto h = unstarted.handle();
                    unstarted.release();
                    root_chain_holder hld;
                    hld.state_.bind(h, ex_, nullptr);
                    hld.state_.arm_root();
                    auto ch = coro_chain::from_address(&hld.state_);
                    try
                    {
                        auto res = ex_.dispatch(std::move(ch));
                        dispatch_was_noop_ = (res == std::noop_coroutine());
                    }
                    catch(...)
                    {
                        dispatch_threw_ = true;
                    }
                }
            };

            struct observer_service : execution_context::service
            {
                shutdown_service* target_;
                bool* post_threw_out_;
                bool* dispatch_threw_out_;
                bool* dispatch_noop_out_;

                observer_service(
                    execution_context&,
                    shutdown_service& target,
                    bool& pt,
                    bool& dt,
                    bool& dn)
                    : target_(&target)
                    , post_threw_out_(&pt)
                    , dispatch_threw_out_(&dt)
                    , dispatch_noop_out_(&dn)
                {
                }

                void shutdown() override {}

                ~observer_service() override
                {
                    *post_threw_out_ = target_->post_threw_;
                    *dispatch_threw_out_ = target_->dispatch_threw_;
                    *dispatch_noop_out_ = target_->dispatch_was_noop_;
                }
            };

            test_sync_node snode;
            int sframe_destroyed = 0;
            bool post_threw = false;
            bool dispatch_threw = false;
            bool dispatch_was_noop = false;
            {
                sync_context shutting_ctx;
                auto& svc = shutting_ctx.make_service<shutdown_service>(
                    snode, sframe_destroyed);
                shutting_ctx.make_service<observer_service>(
                    svc, post_threw, dispatch_threw, dispatch_was_noop);
            }
            BOOST_TEST(!post_threw);
            BOOST_TEST(!dispatch_threw);
            BOOST_TEST(dispatch_was_noop);
            BOOST_TEST_EQ(snode.resumed, 0);
            BOOST_TEST_EQ(snode.destroyed, 1);
            BOOST_TEST_EQ(sframe_destroyed, 1);
        }

        // target<sync_context>() works across executor_ref, any_executor, and strand
        executor_ref er(ex1);
        any_executor ae(ex1);
        strand<sync_executor> st(ex1);
        executor_ref st_er(st);
        BOOST_TEST(er.context().target<sync_context>() == &singleton);
        BOOST_TEST(ae.context().target<sync_context>() == &singleton);
        BOOST_TEST(st.context().target<sync_context>() == &singleton);
        BOOST_TEST(st_er.context().target<sync_context>() == &singleton);

        // post() throws error::async_not_supported and leaves work_item intact
        test_sync_node node;
        work_item item(&node);
        bool caught = false;
        try
        {
            ex1.post(std::move(item));
        }
        catch(std::system_error const& e)
        {
            caught = true;
            BOOST_TEST(e.code() == error::async_not_supported);
            BOOST_TEST(e.code() == std::errc::operation_not_supported);
            BOOST_TEST(e.code() == std::errc::not_supported);
        }
        BOOST_TEST(caught);
        BOOST_TEST(static_cast<bool>(item));
        BOOST_TEST_EQ(node.resumed, 0);
        BOOST_TEST_EQ(node.destroyed, 0);
        std::ignore = item.release();
    }

    void
    testReturnTypesAndChaining()
    {
        // Void task and frame destruction before return
        int destroyed = 0;
        {
            auto void_coro = [](destroy_count_t) -> task<void> {
                co_await immediate<void>{};
                co_return;
            };
            run_sync()(void_coro(destroy_count_t(destroyed)));
            BOOST_TEST_EQ(destroyed, 1);
        }

        // Value task
        {
            auto step = [](int x) -> task<int> {
                int y = co_await immediate<int>{x * 2};
                co_return y + 2;
            };
            auto outer = [&](int x) -> task<int> {
                int a = co_await step(x);
                int b = co_await step(a);
                co_return a + b;
            };
            BOOST_TEST_EQ(run_sync()(outer(5)), 12 + 26);
        }

        // Move-only return type
        {
            auto make_ptr = []() -> task<std::unique_ptr<int>> {
                co_return std::make_unique<int>(99);
            };
            auto p = run_sync()(make_ptr());
            BOOST_TEST(p != nullptr);
            BOOST_TEST_EQ(*p, 99);
        }

        // results<T> return type ([[nodiscard]] overload)
        {
            auto res_coro = []() -> task<results<std::size_t>> {
                co_return co_await ready(std::size_t{64});
            };
            auto [ec, n] = run_sync()(res_coro());
            BOOST_TEST(!ec);
            BOOST_TEST_EQ(n, 64u);
        }

        // Custom ContextRunnable type (non-capy::task) + rvalue-ref materialization
        {
            auto cvoid = []() -> test::custom_task<void> {
                co_await immediate<void>{};
                co_return;
            };
            run_sync()(cvoid());

            auto cint = []() -> test::custom_task<int> {
                int v = co_await immediate<int>{40};
                co_return v + 2;
            };
            BOOST_TEST_EQ(run_sync()(cint()), 42);

            struct rref_task : test::custom_task<std::string>
            {
                using test::custom_task<std::string>::custom_task;

                rref_task(test::custom_task<std::string>&& base) noexcept
                    : test::custom_task<std::string>(std::move(base))
                {
                }

                std::string&& await_resume()
                {
                    if(auto ep = h_.promise().exception())
                        std::rethrow_exception(ep);
                    return std::move(*h_.promise().result_);
                }
            };
            static_assert(ContextRunnable<rref_task>);
            static_assert(std::is_same_v<
                decltype(run_sync()(std::declval<rref_task>())),
                std::string>);
            auto make_rref = [&]() -> rref_task {
                auto base = []() -> test::custom_task<std::string> {
                    co_return std::string("materialized safely before frame destroy");
                }();
                return rref_task(std::move(base));
            };
            std::string mat = run_sync()(make_rref());
            BOOST_TEST_EQ(mat, "materialized safely before frame destroy");
        }

        // Environment observed inside coroutine
        {
            auto check_env = []() -> task<bool> {
                auto const* env = co_await this_coro::environment;
                auto ex = co_await this_coro::executor;
                co_return env != nullptr &&
                    ex == executor_ref(get_sync_context().get_executor()) &&
                    ex.context().target<sync_context>() == &get_sync_context();
            };
            BOOST_TEST(run_sync()(check_env()));
        }

        // Awaitable inspecting target<sync_context>() reports async_not_supported
        {
            auto probe = []() -> task<std::error_code> {
                auto [ec] = co_await async_probe_op{};
                co_return ec;
            };
            auto ec = run_sync()(probe());
            BOOST_TEST(ec == error::async_not_supported);
            BOOST_TEST(ec == std::errc::operation_not_supported);
            BOOST_TEST(ec == std::errc::not_supported);
        }
    }

    void
    testExceptions()
    {
        int destroyed = 0;
        auto failing = [](destroy_count_t) -> task<int> {
            co_await immediate<void>{};
            throw_test_exception_opaque("sync boom");
            co_return 0;
        };

        bool caught = false;
        try
        {
            (void)run_sync()(failing(destroy_count_t(destroyed)));
        }
        catch(test_exception const& e)
        {
            caught = true;
            BOOST_TEST_EQ(std::string_view(e.what()), "sync boom");
        }
        BOOST_TEST(caught);
        BOOST_TEST_EQ(destroyed, 1);

        // Void coroutine throwing
        bool void_caught = false;
        try
        {
            auto void_fail = []() -> task<void> {
                throw_test_exception_opaque("void boom");
                co_return;
            };
            run_sync()(void_fail());
        }
        catch(test_exception const&)
        {
            void_caught = true;
        }
        BOOST_TEST(void_caught);
    }

    void
    testStopToken()
    {
        auto observe_stop = []() -> task<bool> {
            auto st = co_await this_coro::stop_token;
            co_return st.stop_requested();
        };

        BOOST_TEST(!run_sync()(observe_stop()));

        std::stop_source unstopped;
        BOOST_TEST(!run_sync(unstopped.get_token())(observe_stop()));

        std::stop_source stopped;
        stopped.request_stop();
        BOOST_TEST(run_sync(stopped.get_token())(observe_stop()));

        // Overriding stop token inside run_sync via co_await capy::run(st)
        auto override_stop = [&]() -> task<bool> {
            std::stop_source inner_src;
            co_return co_await capy::run(inner_src.get_token())(observe_stop());
        };
        BOOST_TEST(!run_sync(stopped.get_token())(override_stop()));
    }

    void
    testAllocatorsAndTls()
    {
        lease_resource outer_tls;
        set_current_frame_allocator(&outer_tls);

        // memory_resource* overload (also supports returned lazy child task)
        {
            lease_resource mr;
            auto child = [&]() -> task<int> {
                auto* active = co_await this_coro::frame_allocator;
                BOOST_TEST(active == &mr);
                BOOST_TEST(get_current_frame_allocator() == &mr);
                co_return 7;
            };
            auto parent = [&]() -> task<int> {
                int v = co_await child();
                co_return v * 6;
            };
            int r = run_sync(&mr)(parent());
            BOOST_TEST_EQ(r, 42);
            BOOST_TEST_GE(mr.allocs.load(), 1);
            BOOST_TEST(mr.balanced());
            BOOST_TEST(get_current_frame_allocator() == &outer_tls);

            auto make_escaped = []() -> task<int> { co_return 7; };
            auto factory = [&]() -> task<task<int>> {
                co_return make_escaped();
            };
            int allocs_before = mr.allocs.load();
            task<int> escaped = run_sync(&mr)(factory());
            BOOST_TEST_GT(mr.allocs.load(), allocs_before);
            BOOST_TEST_GT(mr.allocs.load() - mr.deallocs.load(), 0);
            BOOST_TEST_EQ(run_sync()(std::move(escaped)), 7);
            BOOST_TEST(mr.balanced());
            BOOST_TEST(get_current_frame_allocator() == &outer_tls);
        }

        // Standard Allocator overload + LIFO restoration across expressions
        {
            alloc_counts single_c;
            auto val_task = [](int v) -> task<int> { co_return v; };
            BOOST_TEST_EQ(
                run_sync(counting_allocator<int>(single_c))(val_task(42)), 42);
            BOOST_TEST_GE(single_c.allocs.load(), 1);
            BOOST_TEST(single_c.balanced());
            BOOST_TEST(get_current_frame_allocator() == &outer_tls);

            alloc_counts c1;
            alloc_counts c2;
            int sum =
                run_sync(counting_allocator<int>(c1))(val_task(20)) +
                run_sync(counting_allocator<int>(c2))(val_task(22));
            BOOST_TEST_EQ(sum, 42);
            BOOST_TEST(c1.balanced());
            BOOST_TEST(c2.balanced());
            BOOST_TEST(get_current_frame_allocator() == &outer_tls);

            // Mixing run_sync and run_async in one expression preserves LIFO TLS
            int dispatches = 0;
            test_executor tex(dispatches);
            alloc_counts sync_c;
            alloc_counts async_c;
            int async_out = 0;
            int mixed_res = run_sync(counting_allocator<std::byte>(sync_c))(
                (run_async(
                    tex,
                    counting_allocator<std::byte>(async_c),
                    [&](int v) { async_out = v; })(val_task(17)),
                 val_task(25)));
            BOOST_TEST_EQ(mixed_res, 25);
            BOOST_TEST_EQ(async_out, 17);
            BOOST_TEST(sync_c.balanced());
            BOOST_TEST(async_c.balanced());
            BOOST_TEST(get_current_frame_allocator() == &outer_tls);
        }

        // stop_token + memory_resource* and stop_token + Allocator overloads
        {
            std::stop_source src;
            src.request_stop();

            lease_resource mr;
            auto check_mr = [&]() -> task<bool> {
                auto st = co_await this_coro::stop_token;
                auto* fa = co_await this_coro::frame_allocator;
                co_return st.stop_requested() && fa == &mr;
            };
            BOOST_TEST(run_sync(src.get_token(), &mr)(check_mr()));
            BOOST_TEST(mr.balanced());

            alloc_counts counts;
            auto check_alloc = []() -> task<bool> {
                auto st = co_await this_coro::stop_token;
                co_return st.stop_requested();
            };
            BOOST_TEST(run_sync(
                src.get_token(),
                counting_allocator<int>(counts))(check_alloc()));
            BOOST_TEST_GE(counts.allocs.load(), 1);
            BOOST_TEST(counts.balanced());
            BOOST_TEST(get_current_frame_allocator() == &outer_tls);
        }

        // Throwing task argument expression restores saved TLS
        {
            auto make_throwing_arg = []() -> int {
                throw_test_exception_opaque("arg failed");
                return 0;
            };
            auto takes_int = [](int x) -> task<int> { co_return x; };

            lease_resource mr;
            bool caught = false;
            try
            {
                (void)run_sync(&mr)(takes_int(make_throwing_arg()));
            }
            catch(test_exception const&)
            {
                caught = true;
            }
            BOOST_TEST(caught);
            BOOST_TEST_EQ(mr.allocs.load(), 0);
            BOOST_TEST(get_current_frame_allocator() == &outer_tls);
        }

        // Nested co_await capy::run(alloc) inside run_sync
        {
            alloc_counts inner_counts;
            auto inner = []() -> task<int> { co_return 19; };
            auto outer = [&]() -> task<int> {
                int v = co_await capy::run(
                    counting_allocator<char>(inner_counts))(inner());
                co_return v + 23;
            };
            BOOST_TEST_EQ(run_sync()(outer()), 42);
            BOOST_TEST_GE(inner_counts.allocs.load(), 1);
            BOOST_TEST(inner_counts.balanced());
            BOOST_TEST(get_current_frame_allocator() == &outer_tls);
        }

        set_current_frame_allocator(nullptr);
    }

    void
    testStreamsAndPrimitives()
    {
        // Composed read + write over any_read_stream and any_write_stream
        {
            sync_string_reader reader{"Boost.Capy run_sync"};
            std::string output;
            sync_string_writer writer{&output};

            any_read_stream ars(&reader);
            any_write_stream aws(&writer);

            auto copy_exact = [&](std::size_t n) -> task<results<std::size_t>> {
                std::string buf(n, '\0');
                auto [rec, rn] = co_await read(
                    ars, make_buffer(buf.data(), buf.size()));
                if(rec)
                    co_return {rec, rn};
                co_return co_await write(
                    aws, make_buffer(buf.data(), rn));
            };

            auto [ec, n] = run_sync()(copy_exact(19));
            BOOST_TEST(!ec);
            BOOST_TEST_EQ(n, 19u);
            BOOST_TEST_EQ(output, "Boost.Capy run_sync");
        }

        // Mock test::read_stream (await_suspend returns false) + stop_token
        {
            test::read_stream rs;
            rs.provide("abcdef");

            auto read_three = [&]() -> task<std::string> {
                char buf[3]{};
                auto [ec, n] = co_await read(rs, make_buffer(buf, sizeof(buf)));
                if(ec)
                    co_return {};
                co_return std::string(buf, n);
            };
            BOOST_TEST_EQ(run_sync()(read_three()), "abc");

            std::stop_source stopped;
            stopped.request_stop();
            BOOST_TEST_EQ(run_sync(stopped.get_token())(read_three()), "");
        }

        // Uncontended async_mutex works synchronously under run_sync
        {
            async_mutex mtx;
            auto critical = [&]() -> task<int> {
                auto [ec, guard] = co_await mtx.scoped_lock();
                BOOST_TEST(!ec);
                co_return 55;
            };
            BOOST_TEST_EQ(run_sync()(critical()), 55);
        }
    }

    void
    testMultithreaded()
    {
        std::vector<std::thread> threads;
        std::atomic<int> sum{0};
        for(int t = 0; t < 4; ++t)
        {
            threads.emplace_back([&, t] {
                auto compute = [](int base) -> task<int> {
                    int a = co_await immediate<int>{base};
                    co_return a + 1;
                };
                for(int i = 0; i < 200; ++i)
                    sum.fetch_add(run_sync()(compute(t)),
                        std::memory_order_relaxed);
            });
        }
        for(auto& th : threads)
            th.join();
        BOOST_TEST_EQ(sum.load(), 200 * (1 + 2 + 3 + 4));
    }

    void
    testAsyncFailureDeath()
    {
#if !defined(_WIN32)
        // Awaiting an operation that calls executor.post() terminates
        BOOST_TEST(terminates([] {
            auto yields = []() -> task<void> {
                co_await yield_awaitable{};
            };
            run_sync()(yields());
        }));

        // Awaiting when_all (posts runner branches) terminates
        BOOST_TEST(terminates([] {
            auto fanout = []() -> task<void> {
                (void)co_await when_all(ready(), ready());
            };
            run_sync()(fanout());
        }));

        // Awaiting an operation that suspends without posting terminates
        BOOST_TEST(terminates([] {
            parked slot;
            auto parks = [&]() -> task<void> {
                co_await park_awaitable{&slot};
            };
            run_sync()(parks());
        }));

        // Cross-thread dispatch from a worker before resume() returns terminates
        BOOST_TEST(terminates([] {
            struct worker_dispatch_awaitable
            {
                bool await_ready() const noexcept { return false; }

                void await_suspend(
                    std::coroutine_handle<> h,
                    await_context const* env)
                {
                    auto c = env->park(h);
                    auto ex = env->executor;
                    std::thread worker([c = std::move(c), ex]() mutable {
                        auto next = ex.dispatch(std::move(c));
                        if(next != std::noop_coroutine())
                            next.resume();
                    });
                    worker.join();
                }

                void await_resume() const noexcept {}
            };

            auto off_thread = []() -> task<int> {
                co_await worker_dispatch_awaitable{};
                co_return 42;
            };
            (void)run_sync()(off_thread());
        }));

        // Direct cross-thread h.resume() bypassing sync_executor terminates
        BOOST_TEST(terminates([] {
            struct worker_raw_resume_awaitable
            {
                bool await_ready() const noexcept { return false; }

                void await_suspend(
                    std::coroutine_handle<> h,
                    await_context const*)
                {
                    std::thread worker([h] {
                        h.resume();
                    });
                    worker.join();
                }

                void await_resume() const noexcept {}
            };

            auto raw_off_thread = []() -> task<int> {
                co_await worker_raw_resume_awaitable{};
                co_return 42;
            };
            (void)run_sync()(raw_off_thread());
        }));

        // Invoking a named launcher a second time terminates
        BOOST_TEST(terminates([] {
            auto step = []() -> task<int> { co_return 1; };
            auto launcher = run_sync();
            (void)std::move(launcher)(step());
            (void)std::move(launcher)(step());
        }));

        // Invoking a named launcher on another thread terminates
        BOOST_TEST(terminates([] {
            auto step = []() -> task<int> { co_return 1; };
            auto launcher = run_sync();
            std::thread worker([&] {
                (void)std::move(launcher)(step());
            });
            worker.join();
        }));
#endif
    }

    void
    run()
    {
        testSyncContextAndExecutor();
        testReturnTypesAndChaining();
        testExceptions();
        testStopToken();
        testAllocatorsAndTls();
        testStreamsAndPrimitives();
        testMultithreaded();
        testAsyncFailureDeath();
    }
};

TEST_SUITE(
    run_sync_test,
    "boost.capy.ex.run_sync");

} // namespace capy
} // namespace boost
