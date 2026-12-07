//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Demo 2: Callback Caller Driving capy::task<T> Over test::stream
//
// Shows how existing callback-based callers (such as BDE RPC layers) can
// drive a C++20 coroutine I/O operation through root_work_base without
// changing caller signatures or allocating a coroutine trampoline frame.

#include "bde_legacy_tu.hpp"

#include <boost/capy/buffers.hpp>
#include <boost/capy/concept/executor.hpp>
#include <boost/capy/cond.hpp>
#include <boost/capy/detail/await_suspend_helper.hpp>
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/frame_allocator.hpp>
#include <boost/capy/ex/root_promise_base.hpp>
#include <boost/capy/ex/work.hpp>
#include <boost/capy/io/any_stream.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/test/fuse.hpp>
#include <boost/capy/test/stream.hpp>

#include <array>
#include <cctype>
#include <cstddef>
#include <exception>
#include <functional>
#include <iostream>
#include <memory_resource>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <utility>

/*
    Implementation overview:
    - async_callback_op derives from capy::root_work_base so a non-coroutine
      callback caller can drive a ContextAwaitable (capy::task<>) with zero
      trampoline coroutine frame.
    - Before invoking the user callback or error callback, on_resume() destroys
      the child task and deallocates async_callback_op back to the caller's
      pmr arena inside a scope guard while keeping on_resume() noexcept.
    - When loop_context shuts down before a suspended read completes,
      on_abandon() destroys aw_ while env_ and chain_ are still live and
      notifies on_cancel without invoking on_reply.
*/

namespace capy = boost::capy;

namespace {

// Minimal single-threaded work_queue loop so test::stream (which is
// single-threaded) and non-coroutine callbacks share one thread cleanly.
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

// Non-coroutine root operation bridge deriving from capy::root_work_base.
// Allocates itself and the child task frame from the caller's pmr arena,
// with zero extra trampoline coroutine frame.
template<class MakeTask, class OnDone, class OnAbandon, class OnError>
struct async_callback_op final
    : capy::root_work_base<async_callback_op<MakeTask, OnDone, OnAbandon, OnError>>
{
    std::pmr::memory_resource* mr_;
    std::optional<std::invoke_result_t<MakeTask&>> aw_;
    OnDone on_done_;
    OnAbandon on_abandon_;
    OnError on_error_;

    async_callback_op(
        std::pmr::memory_resource* mr,
        MakeTask&& make_task,
        OnDone&& on_done,
        OnAbandon&& on_abandon,
        OnError&& on_error)
        : mr_(mr)
        , on_done_(std::forward<OnDone>(on_done))
        , on_abandon_(std::forward<OnAbandon>(on_abandon))
        , on_error_(std::forward<OnError>(on_error))
    {
        // Install the caller's arena in TLS before constructing the child task
        // so the task's coroutine frame allocates from the same arena.
        struct tls_guard
        {
            std::pmr::memory_resource* saved;
            ~tls_guard() { capy::set_current_frame_allocator(saved); }
        } guard{capy::get_current_frame_allocator()};

        capy::set_current_frame_allocator(mr_);
        aw_.emplace(make_task());
    }

    void start(capy::executor_ref ex)
    {
        auto h = this->bind_chain(ex, {}, mr_);
        if(aw_->await_ready())
        {
            on_resume();
            return;
        }
        auto next = capy::detail::call_await_suspend(&*aw_, h, &this->env_);
        if(next != std::noop_coroutine())
            next.resume();
    }

    void on_resume() noexcept
    {
        if(this->chain_.abandoned())
        {
            on_abandon();
            return;
        }

        OnDone cb(std::move(on_done_));
        OnError err_cb(std::move(on_error_));
        std::optional<decltype(aw_->await_resume())> result;
        std::exception_ptr ep;
        {
            struct destroy_guard
            {
                async_callback_op* self;
                ~destroy_guard()
                {
                    auto* mr = self->mr_;
                    self->aw_.reset();
                    self->~async_callback_op();
                    mr->deallocate(
                        self,
                        sizeof(async_callback_op),
                        alignof(async_callback_op));
                }
            } g{this};
            try
            {
                result.emplace(aw_->await_resume());
            }
            catch(...)
            {
                ep = std::current_exception();
            }
        }
        if(ep)
        {
            err_cb(std::move(ep));
            return;
        }
        cb(std::move(*result));
    }

    void on_abandon() noexcept
    {
        OnAbandon abandon_cb(std::move(on_abandon_));
        auto* mr = mr_;
        aw_.reset();
        this->~async_callback_op();
        mr->deallocate(this, sizeof(async_callback_op), alignof(async_callback_op));
        abandon_cb();
    }
};

template<class MakeTask, class OnDone, class OnAbandon, class OnError>
void launch_callback_op(
    capy::executor_ref ex,
    std::pmr::memory_resource* mr,
    MakeTask&& make_task,
    OnDone&& on_done,
    OnAbandon&& on_abandon,
    OnError&& on_error)
{
    using op_t = async_callback_op<
        std::decay_t<MakeTask>,
        std::decay_t<OnDone>,
        std::decay_t<OnAbandon>,
        std::decay_t<OnError>>;
    void* raw = mr->allocate(sizeof(op_t), alignof(op_t));
    op_t* op = nullptr;
    try
    {
        op = ::new(raw) op_t(
            mr,
            std::forward<MakeTask>(make_task),
            std::forward<OnDone>(on_done),
            std::forward<OnAbandon>(on_abandon),
            std::forward<OnError>(on_error));
    }
    catch(...)
    {
        mr->deallocate(raw, sizeof(op_t), alignof(op_t));
        throw;
    }
    op->start(ex);
}

// C++20 coroutine I/O leaf: reads until '\n' or EOF, uppercases,
// and writes back using error-code-first capy::results<std::size_t>.
capy::task<capy::results<std::size_t>>
echo_step(capy::any_stream& stream)
{
    std::array<char, 64> buf{};
    std::size_t total_written = 0;
    bool saw_newline = false;

    while(!saw_newline)
    {
        auto [ec, n] = co_await stream.read_some(
            capy::mutable_buffer(buf.data(), buf.size()));
        if(n > 0)
        {
            for(std::size_t i = 0; i < n; ++i)
            {
                if(buf[i] == '\n')
                    saw_newline = true;
                buf[i] = static_cast<char>(
                    std::toupper(static_cast<unsigned char>(buf[i])));
            }

            std::size_t written = 0;
            while(written < n)
            {
                auto [wec, wn] = co_await stream.write_some(
                    capy::const_buffer(buf.data() + written, n - written));
                written += wn;
                total_written += wn;
                if(wec)
                    co_return capy::results<std::size_t>{wec, total_written};
            }
        }
        if(ec == capy::cond::eof)
            break;
        if(ec)
            co_return capy::results<std::size_t>{ec, total_written};
    }

    co_return capy::results<std::size_t>{std::error_code{}, total_written};
}

// Plain non-coroutine legacy caller API: signature stays callback-based.
void legacy_rpc_echo(
    capy::executor_ref ex,
    std::pmr::memory_resource* mr,
    capy::any_stream& stream,
    std::function<void(bde_demo::bde_error, std::size_t)> on_reply,
    std::function<void()> on_cancel = {},
    std::function<void(std::exception_ptr)> on_error = {})
{
    launch_callback_op(
        ex,
        mr,
        [&stream] { return echo_step(stream); },
        [cb = std::move(on_reply)](capy::results<std::size_t> r) {
            auto [ec, bytes] = r;
            cb(bde_demo::bde_error::from_ec(ec), bytes);
        },
        [cb = std::move(on_cancel)]() noexcept {
            if(cb)
                cb();
        },
        [cb = std::move(on_error)](std::exception_ptr ep) {
            if(cb)
                cb(std::move(ep));
        });
}

void test_suspended_echo_and_callback()
{
    std::array<std::byte, 4096> storage{};
    bde_demo::counting_pmr_arena arena(storage.data(), storage.size());
    loop_context loop;
    auto ex = loop.get_executor();

    auto [client, peer] = capy::test::make_stream_pair();
    capy::any_stream client_stream{&client};

    bool got_reply = false;
    bde_demo::bde_error reply_err{};
    std::size_t reply_bytes = 0;

    // Start the coroutine I/O operation from a plain callback API.
    // Because no data has been provided yet, echo_step suspends on read_some.
    legacy_rpc_echo(
        ex,
        &arena,
        client_stream,
        [&](bde_demo::bde_error err, std::size_t n) {
            got_reply = true;
            reply_err = err;
            reply_bytes = n;
        });

    bde_demo::check(!got_reply);

    // Post a legacy callback_work item that feeds a line, waking echo_step.
    ex.post(bde_demo::make_callback_work(&arena, [&] {
        peer.provide("hello bde\n");
    }));

    loop.run();

    bde_demo::check(got_reply);
    bde_demo::check(!reply_err);
    bde_demo::check(reply_bytes == 10);
    bde_demo::check(peer.data() == "HELLO BDE\n");
    bde_demo::check(arena.in_use() == 0);
    bde_demo::check(arena.allocs() == arena.deallocs());

    std::cout << "[Demo 2a] Suspended echo via root_work_base: echoed \"HELLO BDE\" ("
              << reply_bytes << " bytes), 0 leaked\n";
}

void test_fuse_error_injection()
{
    std::array<std::byte, 4096> storage{};
    bde_demo::counting_pmr_arena arena(storage.data(), storage.size());

    int error_passes = 0;
    int ok_passes = 0;

    capy::test::fuse f;
    auto r = f.armed([&](capy::test::fuse& f_ref) {
        loop_context loop;
        auto ex = loop.get_executor();
        auto [client, peer] = capy::test::make_stream_pair(f_ref);
        client.set_max_read_size(4);
        peer.provide("pingpong\n");

        capy::any_stream client_stream{&client};
        bool got_reply = false;
        bde_demo::bde_error reply_err{};
        std::size_t reply_bytes = 0;
        std::exception_ptr captured_ep;

        legacy_rpc_echo(
            ex,
            &arena,
            client_stream,
            [&](bde_demo::bde_error err, std::size_t n) {
                got_reply = true;
                reply_err = err;
                reply_bytes = n;
            },
            {},
            [&](std::exception_ptr ep) {
                captured_ep = std::move(ep);
            });

        loop.run();

        if(captured_ep)
            std::rethrow_exception(captured_ep);

        bde_demo::check(got_reply);
        if(reply_err)
        {
            ++error_passes;
        }
        else
        {
            bde_demo::check(reply_bytes == 9);
            bde_demo::check(peer.data() == "PINGPONG\n");
            ++ok_passes;
        }
    });

    bde_demo::check(r.success);
    bde_demo::check(error_passes > 0);
    bde_demo::check(ok_passes >= 1);
    bde_demo::check(arena.in_use() == 0);
    bde_demo::check(arena.allocs() == arena.deallocs());

    std::cout << "[Demo 2b] test::fuse injection: " << error_passes
              << " error-code paths + " << ok_passes
              << " clean passes, 0 leaked\n";
}

void test_abrupt_teardown_while_suspended()
{
    std::array<std::byte, 4096> storage{};
    bde_demo::counting_pmr_arena arena(storage.data(), storage.size());

    bool reply_called = false;
    bool abandon_called = false;

    {
        loop_context loop;
        auto ex = loop.get_executor();
        auto [client, peer] = capy::test::make_stream_pair();
        capy::any_stream client_stream{&client};

        legacy_rpc_echo(
            ex,
            &arena,
            client_stream,
            [&](bde_demo::bde_error, std::size_t) { reply_called = true; },
            [&] { abandon_called = true; });

        bde_demo::check(arena.in_use() > 0);

        // Destroying peer wakes the suspended read and posts coro_chain into
        // loop's work_queue; destroying loop without running clears work_queue
        // and calls on_abandon() without invoking on_reply.
        {
            auto drop_peer = std::move(peer);
        }
    }

    bde_demo::check(!reply_called);
    bde_demo::check(abandon_called);
    bde_demo::check(arena.in_use() == 0);
    bde_demo::check(arena.allocs() == arena.deallocs());

    std::cout << "[Demo 2c] Abrupt teardown while suspended: "
              << "on_abandon ran cleanly, 0 leaked\n";
}

} // namespace

int main()
{
    test_suspended_echo_and_callback();
    test_fuse_error_injection();
    test_abrupt_teardown_while_suspended();
    return 0;
}
