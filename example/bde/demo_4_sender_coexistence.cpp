//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Demo 4: Real BDE Coexistence with P2300 std::execution Senders
//
// Uses minimal self-contained P2300-style receiver hooks (zero external
// stdexec dependency) together with real BDE allocators
// (bslma::TestAllocator + bdlma::ConcurrentMultipoolAllocator) to run a
// zero-allocation schedule_op, a BDE callback_work, and a multi-frame
// capy::task<int> via root_work_base through one work_queue.

#include "bde_legacy_tu.hpp"

#include <boost/capy/concept/executor.hpp>
#include <boost/capy/detail/await_suspend_helper.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/frame_allocator.hpp>
#include <boost/capy/ex/root_promise_base.hpp>
#include <boost/capy/ex/work.hpp>
#include <boost/capy/task.hpp>

#include <bdlma_concurrentmultipoolallocator.h>
#include <bslma_testallocator.h>

#include <coroutine>
#include <cstddef>
#include <exception>
#include <iostream>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

/*
    Implementation overview:
    - queue_context::~queue_context() calls shutdown() before queue_.clear()
      so chain_state::abandon() destroys suspended chains in place rather
      than reposting them.
    - Part 4b keeps bridge and sched_op alive until std::optional<queue_context>
      is reset, ensuring queued operation states remain valid during teardown.
    - sender_bridge_op::on_abandon() calls aw_.reset() to destroy awaited
      coroutine frames while chain_ and env_ are still alive before calling
      set_stopped on the receiver.
    - All coroutine frames and callback_work nodes allocate from a real
      bdlma::ConcurrentMultipoolAllocator backed by bslma::TestAllocator,
      proving zero leaked blocks across both normal completion and teardown.
*/

namespace capy = boost::capy;
namespace bslma = BloombergLP::bslma;
namespace bdlma = BloombergLP::bdlma;

namespace {

// Minimal self-contained P2300 receiver completion functions.
namespace mini_exec {

template<class Receiver, class... Args>
void set_value(Receiver&& r, Args&&... args) noexcept
{
    std::move(r).set_value(std::forward<Args>(args)...);
}

template<class Receiver>
void set_stopped(Receiver&& r) noexcept
{
    std::move(r).set_stopped();
}

template<class Receiver>
void set_error(Receiver&& r, std::exception_ptr ep) noexcept
{
    std::move(r).set_error(std::move(ep));
}

} // namespace mini_exec

// Single-threaded work_queue context representing a shared execution queue.
class queue_context : public capy::execution_context
{
    capy::work_queue queue_;
    bool running_ = false;

public:
    class executor_type;

    queue_context()
        : execution_context(this)
    {
    }

    ~queue_context()
    {
        shutdown();
        queue_.clear();
        destroy();
        queue_.clear();
    }

    queue_context(queue_context const&) = delete;
    queue_context& operator=(queue_context const&) = delete;

    void run()
    {
        running_ = true;
        while(auto item = queue_.pop())
            item.resume();
        running_ = false;
    }

    bool running_in_this_thread() const noexcept
    {
        return running_;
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

class queue_context::executor_type
{
    friend class queue_context;
    queue_context* ctx_ = nullptr;

    explicit executor_type(queue_context& ctx) noexcept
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

inline queue_context::executor_type
queue_context::get_executor() noexcept
{
    return executor_type{*this};
}

static_assert(capy::Executor<queue_context::executor_type>);

// Direction A: Zero-allocation P2300 schedule operation state deriving from
// capy::work_node.
template<class Ex, class Receiver>
struct schedule_op final : capy::work_node
{
    Ex ex_;
    Receiver rcvr_;

    schedule_op(Ex ex, Receiver rcvr) noexcept
        : capy::work_node{&do_resume, &do_destroy, nullptr}
        , ex_(std::move(ex))
        , rcvr_(std::move(rcvr))
    {
    }

    schedule_op(schedule_op const&) = delete;
    schedule_op& operator=(schedule_op const&) = delete;

    static void do_resume(capy::work_node* p) noexcept
    {
        auto* self = static_cast<schedule_op*>(p);
        mini_exec::set_value(std::move(self->rcvr_));
    }

    static void do_destroy(capy::work_node* p) noexcept
    {
        auto* self = static_cast<schedule_op*>(p);
        mini_exec::set_stopped(std::move(self->rcvr_));
    }

    void start() noexcept
    {
        capy::work_item w{this};
        try
        {
            ex_.post(std::move(w));
        }
        catch(...)
        {
            std::ignore = w.release();
            mini_exec::set_error(
                std::move(rcvr_), std::current_exception());
        }
    }
};

// Direction B: Non-allocation P2300 operation state bridging a ContextAwaitable
// (such as capy::task<int>) using capy::root_work_base.
template<class MakeTask, class Receiver>
struct sender_bridge_op final
    : capy::root_work_base<sender_bridge_op<MakeTask, Receiver>>
{
    MakeTask make_task_;
    Receiver rcvr_;
    std::optional<std::invoke_result_t<MakeTask&>> aw_;

    sender_bridge_op(MakeTask make_task, Receiver rcvr) noexcept
        : make_task_(std::move(make_task))
        , rcvr_(std::move(rcvr))
    {
    }

    sender_bridge_op(sender_bridge_op const&) = delete;
    sender_bridge_op& operator=(sender_bridge_op const&) = delete;

    // Restores the frame allocator on exit
    struct tls_guard
    {
        std::pmr::memory_resource* saved;
        ~tls_guard() { capy::set_current_frame_allocator(saved); }
    };

    void start(
        capy::executor_ref ex,
        bslma::Allocator* alloc) noexcept
    {
        // Until start() returns: on_resume() can run in here, and it
        // clears the frame allocator
        tls_guard guard{capy::get_current_frame_allocator()};
        capy::set_current_frame_allocator(alloc);
        aw_.emplace(make_task_());

        auto h = this->bind_chain(ex, {}, alloc);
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

        // A frame made in the receiver could outlive the caller's allocator.
        // Not restored: whatever resumed the operation restores its own.
        capy::set_current_frame_allocator(nullptr);
        try
        {
            auto val = aw_->await_resume();
            aw_.reset();
            mini_exec::set_value(std::move(rcvr_), std::move(val));
        }
        catch(...)
        {
            aw_.reset();
            mini_exec::set_error(
                std::move(rcvr_), std::current_exception());
        }
    }

    void on_abandon() noexcept
    {
        aw_.reset();
        // As in on_resume(), but restored: an abandon in place runs on the
        // stack of any caller.
        tls_guard guard{capy::get_current_frame_allocator()};
        capy::set_current_frame_allocator(nullptr);
        mini_exec::set_stopped(std::move(rcvr_));
    }
};

struct yield_to_queue
{
    bool await_ready() const noexcept { return false; }

    void await_suspend(
        std::coroutine_handle<> h,
        capy::await_context const* env) const noexcept
    {
        env->executor.post(env->park(h));
    }

    void await_resume() const noexcept {}
};

struct log_receiver
{
    std::vector<std::string>* log = nullptr;
    std::string tag;
    int* stopped_count = nullptr;

    void set_value() && noexcept
    {
        log->push_back(tag + ":set_value");
    }

    void set_value(int v) && noexcept
    {
        bde_demo::check(capy::get_current_frame_allocator() == nullptr);
        log->push_back(tag + ":set_value=" + std::to_string(v));
    }

    void set_stopped() && noexcept
    {
        if(stopped_count)
            ++(*stopped_count);
        log->push_back(tag + ":set_stopped");
    }

    void set_error(std::exception_ptr) && noexcept
    {
        bde_demo::check(false);
    }
};

struct frame_guard
{
    std::vector<std::string>* log = nullptr;
    char const* label = nullptr;

    ~frame_guard()
    {
        if(log)
            log->emplace_back(label);
    }
};

capy::task<int> leaf_task(std::vector<std::string>& unwind_log)
{
    frame_guard g{&unwind_log, "c local"};
    co_await yield_to_queue{};
    g.log = nullptr;
    co_return 42;
}

capy::task<int> mid_task(std::vector<std::string>& unwind_log)
{
    frame_guard g{&unwind_log, "b local"};
    int v = co_await leaf_task(unwind_log);
    g.log = nullptr;
    co_return v;
}

capy::task<int> root_task(std::vector<std::string>& unwind_log)
{
    frame_guard g{&unwind_log, "a local"};
    int v = co_await mid_task(unwind_log);
    g.log = nullptr;
    co_return v;
}

void test_normal_coexistence()
{
    bslma::TestAllocator ta("demo4a", false);
    std::vector<std::string> event_log;
    std::vector<std::string> unwind_log;
    int stopped = 0;

    {
        bdlma::ConcurrentMultipoolAllocator multipool(&ta);
        queue_context ctx;
        auto ex = ctx.get_executor();

        // 1. P2300 schedule_op (0 heap allocations, derives from work_node)
        schedule_op sched_op(ex, log_receiver{&event_log, "sender", &stopped});
        sched_op.start();

        // 2. BDE-allocated callback_work
        ex.post(bde_demo::make_callback_work(&multipool, [&] {
            event_log.emplace_back("bde:callback");
        }));

        // 3. C++20 task<int> driven by P2300 sender_bridge_op (root_work_base)
        auto* const sentinel = std::pmr::null_memory_resource();
        capy::set_current_frame_allocator(sentinel);
        sender_bridge_op bridge(
            [&] { return root_task(unwind_log); },
            log_receiver{&event_log, "coro", &stopped});
        bridge.start(ex, &multipool);
        bde_demo::check(capy::get_current_frame_allocator() == sentinel);
        capy::set_current_frame_allocator(nullptr);

        ctx.run();
    }

    bde_demo::check(stopped == 0);
    bde_demo::check(unwind_log.empty());
    bde_demo::check(event_log == std::vector<std::string>{
        "sender:set_value",
        "bde:callback",
        "coro:set_value=42"
    });
    bde_demo::check(ta.numBlocksInUse() == 0);
    bde_demo::check(ta.numAllocations() == ta.numDeallocations());

    std::cout << "[Demo 4a] Coexistence in one FIFO work_queue (real bdlma::ConcurrentMultipoolAllocator): "
              << "sender + BDE callback + task<int> completed in order, 0 leaked\n";
}

void test_abrupt_teardown_coexistence()
{
    bslma::TestAllocator ta("demo4b", false);
    std::vector<std::string> event_log;
    std::vector<std::string> unwind_log;
    int stopped = 0;
    bool cb_ran = false;

    {
        bdlma::ConcurrentMultipoolAllocator multipool(&ta);
        std::optional<queue_context> ctx;
        ctx.emplace();
        auto ex = ctx->get_executor();

        sender_bridge_op bridge(
            [&] { return root_task(unwind_log); },
            log_receiver{&event_log, "coro", &stopped});
        bridge.start(ex, &multipool);

        schedule_op sched_op(ex, log_receiver{&event_log, "sender", &stopped});
        sched_op.start();

        ex.post(bde_demo::make_callback_work(&multipool, [&] {
            cb_ran = true;
        }));

        // Destroy queue_context while bridge and sched_op are still alive:
        // ~queue_context()'s queue_.clear() resets all 3 items safely before
        // ~work_queue() runs on an empty queue.
        ctx.reset();
    }

    bde_demo::check(!cb_ran);
    bde_demo::check(stopped == 2);
    bde_demo::check(unwind_log == std::vector<std::string>{
        "c local",
        "b local",
        "a local"
    });
    bde_demo::check(event_log == std::vector<std::string>{
        "coro:set_stopped",
        "sender:set_stopped"
    });
    bde_demo::check(ta.numBlocksInUse() == 0);
    bde_demo::check(ta.numAllocations() == ta.numDeallocations());

    std::cout << "[Demo 4b] Abrupt teardown of mixed work_queue (real bslma::TestAllocator): "
              << "set_stopped delivered x2, callback freed, c->b->a unwound, 0 leaked\n";
}

} // namespace

int main()
{
    test_normal_coexistence();
    test_abrupt_teardown_coexistence();
    return 0;
}
