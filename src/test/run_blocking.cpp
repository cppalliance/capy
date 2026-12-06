//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#include <boost/capy/test/run_blocking.hpp>

#include <boost/capy/coro_chain.hpp>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <system_error>
#include <utility>

namespace boost {
namespace capy {
namespace test {

namespace {

// The context whose run() is on this thread's stack. Only there is it
// safe to resume dispatched work inline.
thread_local blocking_context const* running_ = nullptr;

} // namespace

struct blocking_context::impl
{
    std::mutex mtx;
    std::condition_variable cv;
    chain_queue queue;
    std::exception_ptr ep;
    std::size_t outstanding_work = 0;
    bool done = false;
    bool abandoned = false;
};

blocking_context::blocking_context()
    : execution_context(this)
    , impl_(new impl)
{
}

blocking_context::~blocking_context()
{
    auto drain = [this]
    {
        for(;;)
        {
            chain_queue batch;
            {
                std::lock_guard<std::mutex> lock(impl_->mtx);
                if(impl_->queue.empty())
                    return;
                batch = std::move(impl_->queue);
            }
            batch.clear();
        }
    };
    shutdown();
    drain();
    destroy();
    drain();
    delete impl_;
}

blocking_executor
blocking_context::get_executor() noexcept
{
    return blocking_executor{this};
}

void
blocking_context::on_work_started() noexcept
{
    std::lock_guard<std::mutex> lock(impl_->mtx);
    ++impl_->outstanding_work;
}

void
blocking_context::on_work_finished() noexcept
{
    std::lock_guard<std::mutex> lock(impl_->mtx);
    if(--impl_->outstanding_work == 0 && impl_->done)
        impl_->cv.notify_one();
}

void
blocking_context::signal_done() noexcept
{
    std::lock_guard<std::mutex> lock(impl_->mtx);
    impl_->done = true;
    impl_->cv.notify_one();
}

void
blocking_context::signal_done(
    std::exception_ptr ep) noexcept
{
    std::lock_guard<std::mutex> lock(impl_->mtx);
    impl_->ep = ep;
    impl_->done = true;
    impl_->cv.notify_one();
}

void
blocking_context::signal_abandoned() noexcept
{
    std::lock_guard<std::mutex> lock(impl_->mtx);
    impl_->abandoned = true;
    impl_->done = true;
    impl_->cv.notify_one();
}

void
blocking_context::run()
{
    struct scoped_running
    {
        blocking_context const* prev_;

        explicit scoped_running(blocking_context const* ctx) noexcept
            : prev_(std::exchange(running_, ctx))
        {
        }

        ~scoped_running()
        {
            running_ = prev_;
        }
    } guard(this);

    for(;;)
    {
        coro_chain c;
        {
            std::unique_lock<std::mutex> lock(impl_->mtx);
            impl_->cv.wait(lock, [&] {
                return (impl_->done && impl_->outstanding_work == 0) ||
                    !impl_->queue.empty();
            });
            if(impl_->done && impl_->queue.empty() &&
                impl_->outstanding_work == 0)
                break;
            c = impl_->queue.pop();
        }
        if(c)
            c.resume();
    }
    if(impl_->ep)
        std::rethrow_exception(impl_->ep);
    if(impl_->abandoned)
        throw std::system_error(error::canceled, "task abandoned");
}

void
blocking_context::enqueue(
    coro_chain&& c)
{
    if(!c)
        return;
    std::lock_guard<std::mutex> lock(impl_->mtx);
    impl_->queue.push(std::move(c));
    impl_->cv.notify_one();
}

bool
blocking_executor::operator==(
    blocking_executor const& other) const noexcept
{
    return ctx_ == other.ctx_;
}

blocking_context&
blocking_executor::context() const noexcept
{
    return *ctx_;
}

void
blocking_executor::on_work_started() const noexcept
{
    ctx_->on_work_started();
}

void
blocking_executor::on_work_finished() const noexcept
{
    ctx_->on_work_finished();
}

std::coroutine_handle<>
blocking_executor::dispatch(
    coro_chain&& c) const
{
    if(!c)
        return std::noop_coroutine();
    if(running_ == ctx_)
        return c.release_handle();
    ctx_->enqueue(std::move(c));
    return std::noop_coroutine();
}

void
blocking_executor::post(
    coro_chain&& c) const
{
    ctx_->enqueue(std::move(c));
}

} // namespace test
} // namespace capy
} // namespace boost
