//
// Copyright (c) 2026 Steve Gerbino
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_TEST_UNIT_EX_PRIORITY_EXECUTOR_HPP
#define BOOST_CAPY_TEST_UNIT_EX_PRIORITY_EXECUTOR_HPP

#include <boost/capy/concept/executor.hpp>
#include <boost/capy/coro_chain.hpp>
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/executor_ref.hpp>
#include <boost/capy/ex/frame_allocator.hpp>

#include <atomic>
#include <coroutine>
#include <exception>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>

namespace boost {
namespace capy {
namespace test {

/** Test-only strand-shaped executor that drains high before low.
*/
struct priority_executor_state
{
    std::mutex mutex;
    chain_queue high_q;
    chain_queue low_q;
    bool locked = false;
    std::atomic<std::thread::id> dispatch_thread{};
};

namespace detail {

struct priority_invoker
{
    struct promise_type
    {
        ::boost::capy::chain_state self;

        priority_invoker get_return_object() noexcept
        {
            return {std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_never final_suspend() noexcept { return {}; }
        void return_void() noexcept {}
        void unhandled_exception() { std::terminate(); }
    };

    std::coroutine_handle<promise_type> h_;
};

inline void
drain_list(chain_queue& q) noexcept
{
    while(auto c = q.pop())
        c.resume();
}

inline priority_invoker
make_priority_invoker(priority_executor_state* s)
{
    for(;;)
    {
        s->dispatch_thread.store(
            std::this_thread::get_id(),
            std::memory_order_release);

        chain_queue high_batch;
        chain_queue low_batch;
        {
            std::lock_guard<std::mutex> lk(s->mutex);
            high_batch = std::move(s->high_q);
            low_batch = std::move(s->low_q);
        }

        drain_list(high_batch);
        drain_list(low_batch);

        {
            std::lock_guard<std::mutex> lk(s->mutex);
            if(s->high_q.empty() && s->low_q.empty())
            {
                s->locked = false;
                s->dispatch_thread.store(
                    std::thread::id{},
                    std::memory_order_release);
                co_return;
            }
        }
    }
}

} // namespace detail

/** Executor view over priority_executor_state. Dispatch has the same
    thread-check fast path as strand; post defaults to the low queue.
*/
template<class Ex>
class priority_executor
{
    priority_executor_state* state_;
    Ex inner_ex_;

    enum class priority { high, low };

    void
    enqueue_under_lock(coro_chain&& c, priority p) const noexcept
    {
        if(p == priority::high)
            state_->high_q.push(std::move(c));
        else
            state_->low_q.push(std::move(c));
    }

    void
    post_with_priority(coro_chain&& c, priority p) const
    {
        bool first;
        {
            std::lock_guard<std::mutex> lk(state_->mutex);
            enqueue_under_lock(std::move(c), p);
            first = !state_->locked;
            if(first) state_->locked = true;
        }
        if(first)
            post_invoker();
    }

    void
    post_invoker() const
    {
        auto inv = detail::make_priority_invoker(state_);
        auto& self = inv.h_.promise().self;
        self.bind_root(inv.h_);
        self.arm_root();
        inner_ex_.post(coro_chain::from_address(&self));
    }

public:
    priority_executor(priority_executor_state& state, Ex inner) noexcept(
        std::is_nothrow_move_constructible_v<Ex>)
        : state_(&state)
        , inner_ex_(std::move(inner))
    {
    }

    priority_executor(priority_executor const&) noexcept(
        std::is_nothrow_copy_constructible_v<Ex>) = default;
    priority_executor(priority_executor&&) noexcept(
        std::is_nothrow_move_constructible_v<Ex>) = default;
    priority_executor& operator=(priority_executor const&) = default;
    priority_executor& operator=(priority_executor&&) noexcept(
        std::is_nothrow_move_assignable_v<Ex>) = default;

    bool
    operator==(priority_executor const& other) const noexcept
    {
        return state_ == other.state_;
    }

    auto&
    context() const noexcept
    {
        return inner_ex_.context();
    }

    void on_work_started() const noexcept { inner_ex_.on_work_started(); }
    void on_work_finished() const noexcept { inner_ex_.on_work_finished(); }

    bool
    running_in_this_thread() const noexcept
    {
        return state_->dispatch_thread.load(std::memory_order_acquire)
            == std::this_thread::get_id();
    }

    std::coroutine_handle<>
    dispatch(coro_chain&& c) const
    {
        if(running_in_this_thread())
            return c.release_handle();
        post_with_priority(std::move(c), priority::low);
        return std::noop_coroutine();
    }

    void
    post(coro_chain&& c) const
    {
        post_with_priority(std::move(c), priority::low);
    }

    void
    post_high(coro_chain&& c) const
    {
        post_with_priority(std::move(c), priority::high);
    }

    void
    post_low(coro_chain&& c) const
    {
        post_with_priority(std::move(c), priority::low);
    }
};

} // namespace test
} // namespace capy
} // namespace boost

#endif
