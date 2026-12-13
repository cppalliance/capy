//
// Copyright (c) 2026 Steve Gerbino
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#include "awaitable_sender.hpp"
#include "awaitable_sender_base.hpp"
#include "read_op.hpp"

#include <boost/capy.hpp>

#include <stdexec/execution.hpp>

#include <chrono>
#include <coroutine>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <latch>
#include <stdexcept>
#include <stop_token>
#include <system_error>
#include <thread>
#include <memory>
#include <memory_resource>
#include <tuple>
#include <type_traits>
#include <utility>

namespace capy = boost::capy;
namespace ex = stdexec;

static int failures = 0;

#define CHECK(cond) \
    do { \
        if(!(cond)) \
        { \
            ++failures; \
            std::cerr << "FAIL " << __FILE__ << ":" \
                << __LINE__ << ": " #cond "\n"; \
        } \
    } while(0)

enum class channel { none, value, error, stopped };

struct test_outcome
{
    channel ch = channel::none;
    std::size_t n = 0;
    int i = 0;
    std::error_code ec{};
};

template<class Token>
struct test_env
{
    capy::executor_ref ex_;
    Token tok_;

    auto query(capy::get_context_executor_t const&) const noexcept
        -> capy::executor_ref
    {
        return ex_;
    }

    auto query(ex::get_stop_token_t const&) const noexcept
        -> Token
    {
        return tok_;
    }
};

template<class Token>
struct test_receiver
{
    using receiver_concept = ex::receiver_t;

    test_env<Token> env_;
    test_outcome* out_;
    std::latch* done_;

    auto get_env() const noexcept -> test_env<Token>
    {
        return env_;
    }

    void set_value() && noexcept
    {
        out_->ch = channel::value;
        done_->count_down();
    }

    void set_value(std::size_t n) && noexcept
    {
        out_->ch = channel::value;
        out_->n = n;
        done_->count_down();
    }

    void set_value(int i) && noexcept
    {
        out_->ch = channel::value;
        out_->i = i;
        done_->count_down();
    }

    void set_error(std::error_code ec) && noexcept
    {
        out_->ch = channel::error;
        out_->ec = ec;
        done_->count_down();
    }

    void set_error(std::exception_ptr) && noexcept
    {
        out_->ch = channel::error;
        done_->count_down();
    }

    void set_stopped() && noexcept
    {
        out_->ch = channel::stopped;
        done_->count_down();
    }
};

// Connect, start, and wait for any sender against a fresh
// single-thread pool; returns the observed completion.
template<class Sender, class Token = std::stop_token>
test_outcome run(Sender&& sndr, Token tok = {})
{
    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    std::latch done(1);
    test_outcome out;
    auto op = ex::connect(
        std::forward<Sender>(sndr),
        test_receiver<Token>{
            {pool_ex, tok}, &out, &done});
    ex::start(op);
    done.wait();
    return out;
}

// Poll a latch with a deadline so a cancellation regression fails
// the suite instead of hanging it. Returns false on timeout; the
// caller must then exit the process, because abandoning a pending
// operation whose state lives on its stack would be use-after-free.
bool await_latch(
    std::latch& l,
    std::chrono::milliseconds limit)
{
    auto deadline = std::chrono::steady_clock::now() + limit;
    while(!l.try_wait())
    {
        if(std::chrono::steady_clock::now() > deadline)
            return false;
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    return true;
}

#define WAIT_OR_DIE(latch) \
    do { \
        if(!await_latch(latch, std::chrono::seconds(2))) \
        { \
            ++failures; \
            std::cerr << "FAIL " << __FILE__ << ":" \
                << __LINE__ \
                << ": timeout waiting for completion\n"; \
            std::_Exit(1); \
        } \
    } while(0)

// Mock ContextAwaitable with a scripted error_code result,
// completing through the environment's executor.
struct ec_op
{
    std::error_code ec_{};

    bool await_ready() const noexcept { return false; }

    auto await_suspend(
        std::coroutine_handle<> h,
        capy::await_context const* env)
    {
        env->executor.post(env->park(h));
        return std::noop_coroutine();
    }

    std::error_code await_resume() noexcept { return ec_; }
};

// Mock ContextAwaitable with a scripted compound (ec, n) result.
struct compound_op
{
    std::error_code ec_{};
    std::size_t n_ = 0;

    bool await_ready() const noexcept { return false; }

    auto await_suspend(
        std::coroutine_handle<> h,
        capy::await_context const* env)
    {
        env->executor.post(env->park(h));
        return std::noop_coroutine();
    }

    capy::results<std::size_t> await_resume() noexcept
    {
        return {ec_, n_};
    }
};

// The sanctioned path for compound results: a task<error_code>
// wrapper inspects the full result, moves the payload out
// through a side channel, and returns only the code — the
// wrapper, not the bridge, decides the payload's fate.
capy::task<std::error_code> read_some(
    compound_op op, std::size_t* n_out)
{
    auto [ec, n] = co_await std::move(op);
    *n_out = n;
    co_return ec;
}

static_assert(capy::AwaitableSender<capy::counted_read_op>);

// Mock ContextAwaitable that completes with no payload at all
// (the `void` row of make_sigs, distinct from `results<>`'s
// 1-tuple-ec row exercised by async_waker).
struct void_op
{
    bool await_ready() const noexcept { return false; }

    auto await_suspend(
        std::coroutine_handle<> h,
        capy::await_context const* env)
    {
        env->executor.post(env->park(h));
        return std::noop_coroutine();
    }

    void await_resume() noexcept {}
};

// Mock ContextAwaitable returning a plain value type, unrelated to
// error_code (the "other T" row of make_sigs).
struct value_op
{
    bool await_ready() const noexcept { return false; }

    auto await_suspend(
        std::coroutine_handle<> h,
        capy::await_context const* env)
    {
        env->executor.post(env->park(h));
        return std::noop_coroutine();
    }

    int await_resume() noexcept { return 17; }
};

// Mock ContextAwaitable whose await_resume() can throw, exercising
// awaitable_op_state's conditional try/catch -> set_error(exception_ptr).
struct throwing_op
{
    bool await_ready() const noexcept { return false; }

    auto await_suspend(
        std::coroutine_handle<> h,
        capy::await_context const* env)
    {
        env->executor.post(env->park(h));
        return std::noop_coroutine();
    }

    std::size_t await_resume()
    {
        throw std::runtime_error("throwing_op");
    }
};

void test_compound_workaround_success()
{
    std::size_t n = 0;
    auto out = run(capy::as_sender(read_some(
        compound_op{.ec_ = {}, .n_ = 42}, &n)));
    CHECK(out.ch == channel::value);
    CHECK(n == 42);
}

void test_compound_workaround_partial()
{
    // Partial success: the error reaches the error channel and
    // the byte count still reaches the caller.
    auto expected = std::make_error_code(
        std::errc::connection_reset);
    std::size_t n = 0;
    auto out = run(capy::as_sender(read_some(
        compound_op{.ec_ = expected, .n_ = 3}, &n)));
    CHECK(out.ch == channel::error);
    CHECK(out.ec == expected);
    CHECK(n == 3);
}

void test_counted_read_success()
{
    // The count is already in caller-owned state when the
    // continuation runs, so the pipeline can consume it there.
    std::size_t n = 0;
    auto out = run(ex::then(
        capy::counted_read_op::result({}, 42, &n),
        [&] { return n; }));
    CHECK(out.ch == channel::value);
    CHECK(out.n == 42);
}

void test_counted_read_partial()
{
    // Partial success through the base: the disposition routes to
    // the error channel while the count survives out-of-band.
    auto expected = std::make_error_code(
        std::errc::connection_reset);
    std::size_t n = 0;
    auto out = run(capy::counted_read_op::result(expected, 3, &n));
    CHECK(out.ch == channel::error);
    CHECK(out.ec == expected);
    CHECK(n == 3);
}

void test_canceled_ec_routes_stopped()
{
    // A canceled disposition surfaces on the stopped channel even
    // though the environment's token was never triggered.
    auto out = run(capy::as_sender(ec_op{
        std::make_error_code(
            std::errc::operation_canceled)}));
    CHECK(out.ch == channel::stopped);
}

void test_value_survives_racing_stop()
{
    // The op ignores tokens and reports success in-band; a stop
    // request that merely landed by completion time must not
    // discard the result.
    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    ex::inplace_stop_source ss;
    ss.request_stop();
    std::latch done(1);
    test_outcome out;
    auto op = ex::connect(
        capy::as_sender(ec_op{}),
        test_receiver<ex::inplace_stop_token>{
            {pool_ex, ss.get_token()}, &out, &done});
    ex::start(op);
    done.wait();
    CHECK(out.ch == channel::value);
}

void test_empty_results_success()
{
    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    capy::async_waker waker;
    std::latch done(1);
    test_outcome out;
    auto op = ex::connect(
        capy::as_sender(waker.wait()),
        test_receiver<std::stop_token>{
            {pool_ex, {}}, &out, &done});
    ex::start(op);
    waker.wake();
    done.wait();
    CHECK(out.ch == channel::value);
}

void test_void_op_success()
{
    auto out = run(capy::as_sender(void_op{}));
    CHECK(out.ch == channel::value);
}

void test_value_op_success()
{
    auto out = run(capy::as_sender(value_op{}));
    CHECK(out.ch == channel::value);
    CHECK(out.i == 17);
}

void test_throwing_op_error()
{
    auto out = run(capy::as_sender(throwing_op{}));
    CHECK(out.ch == channel::error);
}

void test_ec_success()
{
    auto out = run(capy::as_sender(ec_op{}));
    CHECK(out.ch == channel::value);
}

void test_ec_error()
{
    auto expected = std::make_error_code(
        std::errc::connection_reset);
    auto out = run(capy::as_sender(ec_op{expected}));
    CHECK(out.ch == channel::error);
    CHECK(out.ec == expected);
}

void test_cancel_std_token()
{
    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    capy::async_waker waker;
    std::stop_source ss;
    std::latch done(1);
    test_outcome out;
    auto op = ex::connect(
        capy::as_sender(waker.wait()),
        test_receiver<std::stop_token>{
            {pool_ex, ss.get_token()}, &out, &done});
    ex::start(op);
    ss.request_stop();
    WAIT_OR_DIE(done);
    CHECK(out.ch == channel::stopped);
}

void test_cancel_inplace_token()
{
    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    capy::async_waker waker;
    ex::inplace_stop_source ss;
    std::latch done(1);
    test_outcome out;

    // Rescue thread: if the bridge is broken the waker never
    // observes the stop; wake it late so the test fails on the
    // channel check instead of hanging.
    std::thread rescue([&] {
        std::this_thread::sleep_for(
            std::chrono::milliseconds(200));
        waker.wake();
    });

    auto op = ex::connect(
        capy::as_sender(waker.wait()),
        test_receiver<ex::inplace_stop_token>{
            {pool_ex, ss.get_token()}, &out, &done});
    ex::start(op);
    ss.request_stop();
    done.wait();
    rescue.join();
    CHECK(out.ch == channel::stopped);
}

void test_then_pipeline()
{
    auto out = run(ex::then(
        capy::as_sender(value_op{}),
        [](int i) { return i + 25; }));
    CHECK(out.ch == channel::value);
    CHECK(out.i == 42);
}

void test_read_op_native_success()
{
    auto out = run(capy::read_op::result({}));
    CHECK(out.ch == channel::value);
}

void test_read_op_native_error()
{
    auto expected = std::make_error_code(
        std::errc::broken_pipe);
    auto out = run(capy::read_op::result(expected));
    CHECK(out.ch == channel::error);
    CHECK(out.ec == expected);
}

void test_read_op_immediate()
{
    auto out = run(capy::read_op::immediate({}));
    CHECK(out.ch == channel::value);
}

void test_read_op_stopped()
{
    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    ex::inplace_stop_source ss;
    std::latch done(1);
    test_outcome out;
    auto o = ex::connect(
        capy::read_op::waits_for_stop(),
        test_receiver<ex::inplace_stop_token>{
            {pool_ex, ss.get_token()}, &out, &done});
    ex::start(o);
    ss.request_stop();
    WAIT_OR_DIE(done);
    CHECK(out.ch == channel::stopped);
}

void test_read_op_stopped_before_start()
{
    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    ex::inplace_stop_source ss;
    std::latch done(1);
    test_outcome out;
    auto o = ex::connect(
        capy::read_op::waits_for_stop(),
        test_receiver<ex::inplace_stop_token>{
            {pool_ex, ss.get_token()}, &out, &done});
    // Stop before start: exercises read_op's pre-check, which
    // must resume inline instead of arming a stop_callback that
    // would fire synchronously during construction.
    ss.request_stop();
    ex::start(o);
    WAIT_OR_DIE(done);
    CHECK(out.ch == channel::stopped);
}

void test_read_op_through_adaptor()
{
    auto out = run(capy::as_sender(capy::read_op::result({})));
    CHECK(out.ch == channel::value);
}

// Symmetric with test_cancel_std_token, but for the native
// awaitable_sender_base path (token_passthrough) instead of as_sender.
void test_read_op_cancel_std_token()
{
    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    std::stop_source ss;
    std::latch done(1);
    test_outcome out;
    auto o = ex::connect(
        capy::read_op::waits_for_stop(),
        test_receiver<std::stop_token>{
            {pool_ex, ss.get_token()}, &out, &done});
    ex::start(o);
    ss.request_stop();
    WAIT_OR_DIE(done);
    CHECK(out.ch == channel::stopped);
}

// Symmetric with test_read_op_immediate, but through as_sender().
void test_adaptor_immediate()
{
    auto out = run(capy::as_sender(
        capy::read_op::immediate({})));
    CHECK(out.ch == channel::value);
}

void test_read_op_then_pipeline()
{
    auto out = run(ex::then(
        capy::read_op::result({}),
        [] { return 42; }));
    CHECK(out.ch == channel::value);
    CHECK(out.i == 42);
}

// sync_wait's environment provides get_scheduler but neither
// get_context_executor nor a stop token; these exercise the scheduler
// bridge end-to-end on the run_loop.
void test_sync_wait_value()
{
    auto r = ex::sync_wait(capy::read_op::result({}));
    CHECK(r.has_value());
}

void test_sync_wait_pipeline()
{
    auto r = ex::sync_wait(ex::then(
        capy::read_op::result({}),
        [] { return 42; }));
    CHECK(r.has_value());
    CHECK(std::get<0>(*r) == 42);
}

void test_sync_wait_error_throws()
{
    bool caught = false;
    try
    {
        (void)ex::sync_wait(capy::read_op::result(
            std::make_error_code(std::errc::broken_pipe)));
    }
    catch(...)
    {
        caught = true;
    }
    CHECK(caught);
}

// Records the frame allocator the machinery hands to the op.
struct alloc_probe_op
{
    std::pmr::memory_resource** out_;

    bool await_ready() const noexcept { return false; }

    auto await_suspend(
        std::coroutine_handle<> h,
        capy::await_context const* env)
    {
        *out_ = env->frame_allocator;
        env->executor.post(env->park(h));
        return std::noop_coroutine();
    }

    std::error_code await_resume() noexcept { return {}; }
};

struct pmr_env
{
    capy::executor_ref ex_;
    std::pmr::memory_resource* mr_;

    auto query(capy::get_context_executor_t const&) const noexcept
        -> capy::executor_ref
    {
        return ex_;
    }

    auto query(ex::get_allocator_t const&) const noexcept
        -> std::pmr::polymorphic_allocator<>
    {
        return std::pmr::polymorphic_allocator<>(mr_);
    }
};

struct pmr_receiver
{
    using receiver_concept = ex::receiver_t;

    pmr_env env_;
    std::latch* done_;

    auto get_env() const noexcept -> pmr_env { return env_; }

    void set_value() && noexcept { done_->count_down(); }
    void set_error(std::error_code) && noexcept
    {
        done_->count_down();
    }
    void set_error(std::exception_ptr) && noexcept
    {
        done_->count_down();
    }
    void set_stopped() && noexcept { done_->count_down(); }
};

void test_env_allocator_reaches_await_context()
{
    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    std::pmr::monotonic_buffer_resource mr;
    std::pmr::memory_resource* seen = nullptr;
    std::latch done(1);
    auto op = ex::connect(
        capy::as_sender(alloc_probe_op{&seen}),
        pmr_receiver{{pool_ex, &mr}, &done});
    ex::start(op);
    done.wait();
    CHECK(seen == &mr);
}

// Cross-protocol consistency: drive the SAME op through co_await
// and through connect/start, and require identical outcomes. The
// dual-protocol contract (see awaitable_sender_base) makes
// divergence impossible when the op reports its disposition
// in-band; these tests pin that.
capy::task<void> record_outcome(
    capy::read_op op,
    test_outcome* out,
    std::latch* done)
{
    auto [ec] = co_await std::move(op);
    out->ec = ec;
    out->ch = !ec ? channel::value
        : ec == std::errc::operation_canceled
            ? channel::stopped
            : channel::error;
    done->count_down();
}

void test_coawait_matches_sender_success()
{
    auto sender_out = run(capy::read_op::result({}));

    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    test_outcome coawait_out;
    std::latch done(1);
    capy::run_async(pool_ex)(record_outcome(
        capy::read_op::result({}), &coawait_out, &done));
    WAIT_OR_DIE(done);

    CHECK(coawait_out.ch == channel::value);
    CHECK(sender_out.ch == coawait_out.ch);
}

void test_coawait_matches_sender_error()
{
    auto expected = std::make_error_code(
        std::errc::broken_pipe);
    auto sender_out = run(capy::read_op::result(expected));

    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    test_outcome coawait_out;
    std::latch done(1);
    capy::run_async(pool_ex)(record_outcome(
        capy::read_op::result(expected),
        &coawait_out, &done));
    WAIT_OR_DIE(done);

    CHECK(coawait_out.ch == channel::error);
    CHECK(sender_out.ch == coawait_out.ch);
    CHECK(sender_out.ec == coawait_out.ec);
}

void test_coawait_stopped_before_start()
{
    // co_await twin of test_read_op_stopped_before_start: the
    // pre-stopped token must yield a canceled disposition.
    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    std::stop_source ss;
    ss.request_stop();
    test_outcome coawait_out;
    std::latch done(1);
    capy::run_async(pool_ex, ss.get_token())(record_outcome(
        capy::read_op::waits_for_stop(),
        &coawait_out, &done));
    WAIT_OR_DIE(done);
    CHECK(coawait_out.ch == channel::stopped);
}

void test_coawait_stopped_midflight()
{
    // co_await twin of test_read_op_stopped.
    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    std::stop_source ss;
    test_outcome coawait_out;
    std::latch done(1);
    capy::run_async(pool_ex, ss.get_token())(record_outcome(
        capy::read_op::waits_for_stop(),
        &coawait_out, &done));
    ss.request_stop();
    WAIT_OR_DIE(done);
    CHECK(coawait_out.ch == channel::stopped);
}

// Channel splitting is structural, not nominal (P4093): any
// tuple-like leading with error_code splits when it carries no
// payload and is rejected when it does, `results` or not.
static_assert(capy::detail::is_ec_outcome_v<std::error_code>);
static_assert(capy::detail::is_ec_outcome_v<capy::results<>>);
static_assert(capy::detail::is_ec_outcome_v<
    std::tuple<std::error_code>>);
static_assert(capy::detail::is_compound_ec_result_v<
    capy::results<std::size_t>>);
static_assert(capy::detail::is_compound_ec_result_v<
    std::tuple<std::error_code, int>>);
static_assert(capy::detail::is_compound_ec_result_v<
    std::pair<std::error_code, std::size_t>>);
// no tuple protocol, no error_code lead: plain values
static_assert(!capy::detail::is_ec_outcome_v<int> &&
    !capy::detail::is_compound_ec_result_v<int>);
static_assert(!capy::detail::is_compound_ec_result_v<
    std::pair<int, std::error_code>>);

// AwaitableSender partitions the world correctly: read_op models
// both protocols; compound_op is awaitable-only; the as_sender
// wrapper is sender-only (no await_suspend).
static_assert(capy::AwaitableSender<capy::read_op>);
static_assert(capy::ContextAwaitable<compound_op> &&
    !capy::AwaitableSender<compound_op>);
static_assert(
    !capy::ContextAwaitable<capy::awaitable_sender<compound_op>> &&
    !capy::AwaitableSender<capy::awaitable_sender<compound_op>>);

// ensure_sender: identity for dual-protocol ops, lifting for
// awaitable-only ops.
static_assert(std::is_same_v<
    decltype(capy::ensure_sender(
        capy::read_op::result({}))),
    capy::read_op>);
static_assert(std::is_same_v<
    decltype(capy::ensure_sender(ec_op{})),
    capy::awaitable_sender<ec_op>>);

void test_ensure_sender_passthrough()
{
    auto out = run(capy::ensure_sender(
        capy::read_op::result({})));
    CHECK(out.ch == channel::value);
}

void test_ensure_sender_lifts()
{
    auto out = run(capy::ensure_sender(ec_op{}));
    CHECK(out.ch == channel::value);
}

// Holds the chain of what awaits it, as an I/O object does,
// until the test gives it up.
struct held_op
{
    capy::coro_chain* slot_;
    std::latch* parked_;

    bool await_ready() const noexcept { return false; }

    std::coroutine_handle<> await_suspend(
        std::coroutine_handle<> h,
        capy::await_context const* env) noexcept
    {
        *slot_ = env->park(h);
        parked_->count_down();
        return std::noop_coroutine();
    }

    void await_resume() const noexcept {}
};

capy::task<void> await_held(capy::coro_chain* slot, std::latch* parked)
{
    co_await held_op{slot, parked};
}

// An abandoned task delivers no result: the sender completes stopped.
void test_abandoned_task_completes_stopped()
{
    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    capy::coro_chain held;
    std::latch parked(1);
    std::latch done(1);
    test_outcome out;
    auto op = ex::connect(
        capy::as_sender(await_held(&held, &parked)),
        test_receiver<std::stop_token>{
            {pool_ex, {}}, &out, &done});
    ex::start(op);
    WAIT_OR_DIE(parked);
    held.reset();
    WAIT_OR_DIE(done);
    CHECK(out.ch == channel::stopped);
}

// Parks its caller on a standalone chain_state with no bound executor,
// so giving it up destroys the caller in place.
struct unowned_held_op
{
    capy::chain_state* state_;
    capy::coro_chain* slot_;
    std::latch* parked_;

    bool await_ready() const noexcept { return false; }

    std::coroutine_handle<> await_suspend(
        std::coroutine_handle<> h,
        capy::await_context const*) noexcept
    {
        state_->bind_root(h);
        state_->set_leaf(h);
        *slot_ = capy::coro_chain::from_address(state_);
        parked_->count_down();
        return std::noop_coroutine();
    }

    void await_resume() const noexcept {}
};

// An awaitable given up in place, with no owner to unwind it, still
// completes the sender stopped.
void test_unowned_abandon_completes_stopped()
{
    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    capy::chain_state state;
    capy::coro_chain held;
    std::latch parked(1);
    std::latch done(1);
    test_outcome out;
    auto op = ex::connect(
        capy::as_sender(unowned_held_op{&state, &held, &parked}),
        test_receiver<std::stop_token>{
            {pool_ex, {}}, &out, &done});
    ex::start(op);
    WAIT_OR_DIE(parked);
    held.reset();
    WAIT_OR_DIE(done);
    CHECK(out.ch == channel::stopped);
}

// stdexec dispatches the C++26 static-template signature query;
// pin read_op's deduced signatures so drift in make_sigs is
// caught at compile time.
static_assert(std::is_same_v<
    decltype(capy::read_op::
        get_completion_signatures<capy::read_op>()),
    ex::completion_signatures<
        ex::set_value_t(),
        ex::set_error_t(std::error_code),
        ex::set_stopped_t()>>);

// Compile-fail probe: uncomment to verify the compound-result
// rejection fires on both paths. Expected diagnostics: "cannot
// be senders" (make_sigs, CRTP path) and "as_sender does not
// accept" (as_sender path).
//
// void probe()
// {
//     (void)capy::as_sender(compound_op{});
// }

// Forwards to a pool, but gives up everything posted to it, as a
// context being torn down does.
struct abandoning_executor
{
    capy::thread_pool::executor_type inner_;

    bool operator==(abandoning_executor const&) const noexcept = default;
    capy::execution_context& context() const noexcept
    {
        return inner_.context();
    }
    void on_work_started() const noexcept { inner_.on_work_started(); }
    void on_work_finished() const noexcept { inner_.on_work_finished(); }
    std::coroutine_handle<> dispatch(capy::coro_chain&& c) const
    {
        return c.release_handle();
    }
    void post(capy::work_item&& c) const
    {
        c.reset();
    }
};

// An op given up after it posted its caller unwinds the caller's chain
// from its owner, so the launch that started it is torn down too.
template<class Op>
void test_posted_op_abandon_unwinds_launch(Op op)
{
    capy::thread_pool pool(1);
    auto alive = std::make_shared<int>();
    std::weak_ptr<int> seen = alive;
    capy::run_async(
        abandoning_executor{pool.get_executor()},
        [alive = std::move(alive)](auto&&...) {})(
        [](Op op) -> capy::task<>
        {
            std::ignore = co_await std::move(op);
        }(std::move(op)));
    CHECK(seen.expired());
}

// pmr_env with a token that gets a stop callback.
struct pmr_stop_env : pmr_env
{
    ex::inplace_stop_token tok_;

    using pmr_env::query;

    auto query(ex::get_stop_token_t const&) const noexcept
        -> ex::inplace_stop_token
    {
        return tok_;
    }
};

struct pmr_stop_receiver
{
    using receiver_concept = ex::receiver_t;

    pmr_stop_env env_;
    std::latch* done_;
    std::pmr::memory_resource** seen_;
    std::unique_ptr<ex::inplace_stop_source>* src_;

    auto get_env() const noexcept -> pmr_stop_env { return env_; }

    void set_value() && noexcept { finish(); }
    void set_error(std::error_code) && noexcept { finish(); }
    void set_error(std::exception_ptr) && noexcept { finish(); }
    void set_stopped() && noexcept { finish(); }

    void finish() noexcept
    {
        *seen_ = capy::get_current_frame_allocator();
        src_->reset();
        done_->count_down();
    }
};

// When the receiver is called, no stop callback stays on its token: the
// receiver destroys the stop source to check this. Its allocator is not
// the frame allocator, because a frame made in the receiver can outlive
// the allocator.
template<class Executor = capy::thread_pool::executor_type, class Sender>
void test_receiver_state_released_on_completion(Sender sndr)
{
    capy::thread_pool pool(1);
    Executor exec{pool.get_executor()};
    std::pmr::monotonic_buffer_resource mr;
    auto src = std::make_unique<ex::inplace_stop_source>();
    std::pmr::memory_resource* seen = &mr;
    std::latch done(1);
    auto op = ex::connect(
        std::move(sndr),
        pmr_stop_receiver{
            {{exec, &mr}, src->get_token()}, &done, &seen, &src});
    ex::start(op);
    WAIT_OR_DIE(done);
    CHECK(!src);
    CHECK(seen != &mr);
}

// Completing inside start() leaves the caller's frame allocator.
template<class Sender>
void test_inline_completion_keeps_frame_allocator(Sender sndr)
{
    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    std::pmr::monotonic_buffer_resource mr;
    std::pmr::monotonic_buffer_resource outer;
    std::latch done(1);
    auto op = ex::connect(
        std::move(sndr),
        pmr_receiver{{pool_ex, &mr}, &done});
    auto* saved = capy::get_current_frame_allocator();
    capy::set_current_frame_allocator(&outer);
    ex::start(op);
    CHECK(done.try_wait());
    CHECK(capy::get_current_frame_allocator() == &outer);
    capy::set_current_frame_allocator(saved);
    WAIT_OR_DIE(done);
}

// An abandoned segment destroyed in place completes on the caller's
// stack, and leaves the caller's frame allocator.
void test_abandon_in_place_keeps_frame_allocator()
{
    capy::thread_pool pool(1);
    auto pool_ex = pool.get_executor();
    std::pmr::monotonic_buffer_resource mr;
    std::pmr::monotonic_buffer_resource outer;
    capy::chain_state state;
    capy::coro_chain held;
    std::latch parked(1);
    std::latch done(1);
    auto op = ex::connect(
        capy::as_sender(unowned_held_op{&state, &held, &parked}),
        pmr_receiver{{pool_ex, &mr}, &done});
    ex::start(op);
    WAIT_OR_DIE(parked);
    auto* saved = capy::get_current_frame_allocator();
    capy::set_current_frame_allocator(&outer);
    held.reset();
    CHECK(capy::get_current_frame_allocator() == &outer);
    capy::set_current_frame_allocator(saved);
    WAIT_OR_DIE(done);
}

// A concrete executor returned by value would dangle inside
// executor_ref, so get_context_executor rejects it.
template<class R>
struct exec_env
{
    R r_;

    auto query(capy::get_context_executor_t const&) const noexcept -> R
    {
        return r_;
    }
};

static_assert(!std::invocable<capy::get_context_executor_t,
    exec_env<capy::thread_pool::executor_type> const&>);
static_assert(std::invocable<capy::get_context_executor_t,
    exec_env<capy::executor_ref> const&>);
static_assert(std::invocable<capy::get_context_executor_t,
    exec_env<capy::executor_ref const&> const&>);
static_assert(std::invocable<capy::get_context_executor_t,
    exec_env<capy::thread_pool::executor_type const&> const&>);

// ex::prop answers with a reference to the executor it stores.
void test_context_executor_prop()
{
    capy::thread_pool pool(1);
    auto r = ex::sync_wait(ex::write_env(
        capy::as_sender(capy::read_op::result({})),
        ex::prop{capy::get_context_executor, pool.get_executor()}));
    CHECK(r.has_value());
}

int main()
{
    test_empty_results_success();
    test_void_op_success();
    test_value_op_success();
    test_throwing_op_error();
    test_ec_success();
    test_ec_error();
    test_compound_workaround_success();
    test_compound_workaround_partial();
    test_counted_read_success();
    test_counted_read_partial();
    test_canceled_ec_routes_stopped();
    test_value_survives_racing_stop();
    test_cancel_std_token();
    test_cancel_inplace_token();
    test_then_pipeline();
    test_read_op_native_success();
    test_read_op_native_error();
    test_read_op_immediate();
    test_read_op_stopped();
    test_read_op_stopped_before_start();
    test_read_op_through_adaptor();
    test_read_op_then_pipeline();
    test_sync_wait_value();
    test_sync_wait_pipeline();
    test_sync_wait_error_throws();
    test_env_allocator_reaches_await_context();
    test_coawait_matches_sender_success();
    test_coawait_matches_sender_error();
    test_coawait_stopped_before_start();
    test_coawait_stopped_midflight();
    test_ensure_sender_passthrough();
    test_ensure_sender_lifts();
    test_read_op_cancel_std_token();
    test_adaptor_immediate();
    test_abandoned_task_completes_stopped();
    test_unowned_abandon_completes_stopped();
    test_posted_op_abandon_unwinds_launch(capy::read_op::result({}));
    std::size_t n = 0;
    test_posted_op_abandon_unwinds_launch(
        capy::counted_read_op::result({}, 0, &n));
    test_receiver_state_released_on_completion(capy::read_op::result({}));
    test_receiver_state_released_on_completion(capy::read_op::immediate({}));
    test_receiver_state_released_on_completion(capy::as_sender(
        []() -> capy::task<> { co_return; }()));
    test_receiver_state_released_on_completion<abandoning_executor>(
        capy::read_op::result({}));
    test_abandon_in_place_keeps_frame_allocator();
    test_inline_completion_keeps_frame_allocator(capy::read_op::immediate({}));
    test_inline_completion_keeps_frame_allocator(capy::as_sender(
        []() -> capy::task<> { co_return; }()));
    test_context_executor_prop();

    if(failures == 0)
        std::cout << "all tests passed\n";
    else
        std::cerr << failures << " test(s) failed\n";
    return failures == 0 ? 0 : 1;
}
