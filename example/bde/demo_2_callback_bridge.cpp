//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Demo 2: Real BDE Callback Caller Driving capy::task<T> Over test::stream
//
// Shows how existing BDE callback-based callers (using bsl::function and
// bslma::TestAllocator) can drive a C++20 coroutine I/O operation through
// root_work_base without changing caller signatures or allocating a
// coroutine trampoline frame.

#include "bde_legacy_tu.hpp"

#include <boost/capy/buffers.hpp>
#include <boost/capy/concept/executor.hpp>
#include <boost/capy/cond.hpp>
#include <boost/capy/detail/await_suspend_helper.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/frame_allocator.hpp>
#include <boost/capy/ex/root_promise_base.hpp>
#include <boost/capy/ex/work.hpp>
#include <boost/capy/io/any_stream.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/test/fuse.hpp>
#include <boost/capy/test/stream.hpp>

#include <bsl_functional.h>
#include <bslma_testallocator.h>

#include <array>
#include <cctype>
#include <cstddef>
#include <exception>
#include <iostream>
#include <optional>
#include <thread>
#include <utility>

/*
    Implementation overview:
    - async_callback_op derives from capy::root_work_base so a non-coroutine
      BDE callback caller (using bsl::function) can drive capy::task<T> with
      zero trampoline coroutine frame.
    - Both async_callback_op and the child task frame allocate through the
      caller's real BloombergLP::bslma::TestAllocator* (which IS-A
      std::pmr::memory_resource*).
    - Before invoking the completion or error callback, on_resume() destroys
      the child task and calls alloc->deleteObject(this) inside a scope guard
      while keeping on_resume() noexcept.
    - When loop_context shuts down before a suspended read completes,
      on_abandon() destroys aw_ while env_ and chain_ are still live and
      invokes on_cancel without invoking on_reply.
*/

namespace capy = boost::capy;
namespace bslma = BloombergLP::bslma;

namespace {

// Single-threaded work_queue loop because test::stream requires one thread.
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

template<class MakeTask, class OnDone, class OnAbandon, class OnError>
struct async_callback_op final
    : capy::root_work_base<async_callback_op<MakeTask, OnDone, OnAbandon, OnError>>
{
    bslma::Allocator* alloc_;
    std::optional<std::invoke_result_t<MakeTask&>> aw_;
    OnDone on_done_;
    OnAbandon on_abandon_;
    OnError on_error_;

    // Restores the frame allocator on exit
    struct tls_guard
    {
        std::pmr::memory_resource* saved;
        ~tls_guard() { capy::set_current_frame_allocator(saved); }
    };

    async_callback_op(
        bslma::Allocator* alloc,
        MakeTask&& make_task,
        OnDone&& on_done,
        OnAbandon&& on_abandon,
        OnError&& on_error)
        : alloc_(alloc)
        , on_done_(std::forward<OnDone>(on_done))
        , on_abandon_(std::forward<OnAbandon>(on_abandon))
        , on_error_(std::forward<OnError>(on_error))
    {
        tls_guard guard{capy::get_current_frame_allocator()};
        capy::set_current_frame_allocator(alloc_);
        aw_.emplace(make_task());
    }

    void start(capy::executor_ref ex)
    {
        // on_resume() can run in here, and it clears the frame allocator
        tls_guard guard{capy::get_current_frame_allocator()};
        auto h = this->bind_chain(ex, {}, alloc_);
        if(aw_->await_ready())
        {
            on_resume();
            return;
        }
        auto next = capy::detail::call_await_suspend(&*aw_, h, &this->env_);
        if(next != std::noop_coroutine())
            capy::safe_resume(next);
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
                    auto* alloc = self->alloc_;
                    self->aw_.reset();
                    alloc->deleteObject(self);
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
        // A frame made in a callback could outlive the caller's allocator.
        // Not restored: whatever resumed the operation restores its own.
        capy::set_current_frame_allocator(nullptr);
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
        auto* alloc = alloc_;
        aw_.reset();
        alloc->deleteObject(this);
        // As in on_resume(), but restored: an abandon in place runs on the
        // stack of any caller.
        tls_guard guard{capy::get_current_frame_allocator()};
        capy::set_current_frame_allocator(nullptr);
        abandon_cb();
    }
};

template<class MakeTask, class OnDone, class OnAbandon, class OnError>
void launch_callback_op(
    capy::executor_ref ex,
    bslma::Allocator* alloc,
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
    auto* op = new (*alloc) op_t(
        alloc,
        std::forward<MakeTask>(make_task),
        std::forward<OnDone>(on_done),
        std::forward<OnAbandon>(on_abandon),
        std::forward<OnError>(on_error));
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

// Plain non-coroutine BDE caller API: uses bsl::function callbacks.
void legacy_rpc_echo(
    capy::executor_ref ex,
    bslma::Allocator* alloc,
    capy::any_stream& stream,
    bsl::function<void(bde_demo::bde_error, std::size_t)> on_reply,
    bsl::function<void()> on_cancel = {},
    bsl::function<void(std::exception_ptr)> on_error = {})
{
    launch_callback_op(
        ex,
        alloc,
        [&stream] { return echo_step(stream); },
        [cb = std::move(on_reply)](capy::results<std::size_t> r) mutable {
            auto [ec, bytes] = r;
            cb(bde_demo::bde_error::from_ec(ec), bytes);
        },
        [cb = std::move(on_cancel)]() mutable noexcept {
            if(cb)
                cb();
        },
        [cb = std::move(on_error)](std::exception_ptr ep) mutable {
            if(cb)
                cb(std::move(ep));
        });
}

void test_suspended_echo_and_callback()
{
    bslma::TestAllocator ta("demo2a", false);
    loop_context loop;
    auto ex = loop.get_executor();

    auto [client, peer] = capy::test::make_stream_pair();
    capy::any_stream client_stream{&client};

    bool got_reply = false;
    bde_demo::bde_error reply_err{};
    std::size_t reply_bytes = 0;

    auto* const sentinel = std::pmr::null_memory_resource();
    capy::set_current_frame_allocator(sentinel);
    legacy_rpc_echo(
        ex,
        &ta,
        client_stream,
        bsl::function<void(bde_demo::bde_error, std::size_t)>(
            bsl::allocator_arg,
            &ta,
            [&](bde_demo::bde_error err, std::size_t n) {
                bde_demo::check(capy::get_current_frame_allocator() == nullptr);
                got_reply = true;
                reply_err = err;
                reply_bytes = n;
            }));

    bde_demo::check(capy::get_current_frame_allocator() == sentinel);
    capy::set_current_frame_allocator(nullptr);
    bde_demo::check(!got_reply);

    ex.post(bde_demo::make_callback_work(&ta, [&] {
        peer.provide("hello bde\n");
    }));

    loop.run();

    bde_demo::check(got_reply);
    bde_demo::check(!reply_err);
    bde_demo::check(reply_bytes == 10);
    bde_demo::check(peer.data() == "HELLO BDE\n");
    bde_demo::check(ta.numBlocksInUse() == 0);
    bde_demo::check(ta.numAllocations() == ta.numDeallocations());

    std::cout << "[Demo 2a] Suspended echo via root_work_base (real bsl::function + bslma::TestAllocator): "
              << "echoed \"HELLO BDE\" (" << reply_bytes << " bytes), 0 leaked\n";
}

void test_fuse_error_injection()
{
    bslma::TestAllocator ta("demo2b", false);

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
            &ta,
            client_stream,
            bsl::function<void(bde_demo::bde_error, std::size_t)>(
                bsl::allocator_arg,
                &ta,
                [&](bde_demo::bde_error err, std::size_t n) {
                    got_reply = true;
                    reply_err = err;
                    reply_bytes = n;
                }),
            bsl::function<void()>(bsl::allocator_arg, &ta),
            bsl::function<void(std::exception_ptr)>(
                bsl::allocator_arg,
                &ta,
                [&](std::exception_ptr ep) {
                    captured_ep = std::move(ep);
                }));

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
    bde_demo::check(ta.numBlocksInUse() == 0);
    bde_demo::check(ta.numAllocations() == ta.numDeallocations());

    std::cout << "[Demo 2b] test::fuse injection: " << error_passes
              << " error-code paths + " << ok_passes
              << " clean passes, 0 leaked\n";
}

void test_abrupt_teardown_while_suspended()
{
    bslma::TestAllocator ta("demo2c", false);

    bool reply_called = false;
    bool abandon_called = false;

    // Outlives loop: ~loop_context unwinds the chain through it
    loop_context::executor_type ex;
    {
        loop_context loop;
        ex = loop.get_executor();
        auto [client, peer] = capy::test::make_stream_pair();
        capy::any_stream client_stream{&client};

        legacy_rpc_echo(
            ex,
            &ta,
            client_stream,
            bsl::function<void(bde_demo::bde_error, std::size_t)>(
                bsl::allocator_arg,
                &ta,
                [&](bde_demo::bde_error, std::size_t) { reply_called = true; }),
            bsl::function<void()>(
                bsl::allocator_arg,
                &ta,
                [&] { abandon_called = true; }));

        bde_demo::check(ta.numBlocksInUse() > 0);

        {
            auto drop_peer = std::move(peer);
        }
    }

    bde_demo::check(!reply_called);
    bde_demo::check(abandon_called);
    bde_demo::check(ta.numBlocksInUse() == 0);
    bde_demo::check(ta.numAllocations() == ta.numDeallocations());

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
