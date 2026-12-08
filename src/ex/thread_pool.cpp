//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/boostorg/capy
//

#include <boost/capy/ex/thread_pool.hpp>
#include <boost/capy/ex/frame_allocator.hpp>
#include <boost/capy/ex/thread_name.hpp>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
# ifndef NOMINMAX
#  define NOMINMAX
# endif
# ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
# endif
# include <windows.h>
#endif

/*
    Thread pool implementation using a shared work queue plus per-worker
    stealable slots.

    Work items are owning coro_chain/work_item handles stored in intrusive
    work_queue lists with zero per-post heap allocation. External threads
    post to the global queue under mutex_; worker threads of this pool
    post continuations to their own cache-line-padded worker_slot when no
    other worker is idle, avoiding global mutex_ contention and
    condition_variable wakeups on worker-to-worker hops while remaining
    stealable by any idle worker.

    Threads are started lazily on first post(), under mutex_, to avoid
    spawning threads for pools that are constructed but never used. A
    stopped pool starts none. Each thread is named with a configurable
    prefix plus index for debugger visibility.

    Work tracking: on_work_started/on_work_finished maintain the atomic
    outstanding_work_ counter. on_work_started is lock-free, and so is
    on_work_finished while the count stays above one. The release that
    may take it to zero is made under mutex_, so join() can't see zero,
    return and let the pool be destroyed while that call still uses it.
    join() blocks until this counter reaches zero, then signals workers
    to stop and joins threads.

    Two shutdown paths:
    - join(): waits for outstanding work to drain, then stops workers.
    - stop(): immediately signals workers to exit; queued work stays queued.
    - Destructor: stop() then join(), then queued work is abandoned.
*/

namespace boost {
namespace capy {

//------------------------------------------------------------------------------

namespace {

#if defined(_WIN32)
class pool_slot_mutex
{
    SRWLOCK lock_ = SRWLOCK_INIT;
public:
    void lock() noexcept { AcquireSRWLockExclusive(&lock_); }
    void unlock() noexcept { ReleaseSRWLockExclusive(&lock_); }
};
#else
using pool_slot_mutex = std::mutex;
#endif

struct worker_context
{
    void const* pool;
    std::size_t index;
};

// Identifies the pool and slot index owning the current worker thread,
// or nullptr if the calling thread is not a pool worker.
thread_local worker_context const* tl_current_worker = nullptr;

} // namespace

class thread_pool::impl
{
    BOOST_CAPY_MSVC_WARNING_PUSH
    BOOST_CAPY_MSVC_WARNING_DISABLE(4324)
    struct alignas(64) worker_slot
    {
        pool_slot_mutex mutex;
        work_queue queue;
        std::atomic<bool> has_work{false};
    };
    BOOST_CAPY_MSVC_WARNING_POP

    work_queue queue_;
    std::atomic<bool> global_has_work_{false};

    void push(work_item&& w) noexcept
    {
        queue_.push(std::move(w));
        global_has_work_.store(!queue_.empty(), std::memory_order_release);
    }

    work_item pop() noexcept
    {
        auto w = queue_.pop();
        if(queue_.empty())
            global_has_work_.store(false, std::memory_order_relaxed);
        return w;
    }

    std::mutex mutex_;
    std::condition_variable work_cv_;
    std::condition_variable done_cv_;
    std::vector<std::thread> threads_;
    std::unique_ptr<worker_slot[]> slots_;
    std::atomic<std::size_t> idle_count_{0};
    std::atomic<std::size_t> outstanding_work_{0};
    std::atomic<bool> stop_flag_{false};
    bool stop_{false};
    bool joined_{false};
    std::size_t num_threads_;
    char thread_name_prefix_[13]{};  // 12 chars max + null terminator
    std::atomic<bool> started_{false};

public:
    ~impl() = default;

    bool
    running_in_this_thread() const noexcept
    {
        auto* wc = tl_current_worker;
        return wc && wc->pool == this;
    }

    // Abandon queued coroutines. Each is taken under the lock, as other
    // threads may still post, and abandoned outside it, as abandoning
    // can post.
    void
    drain_abandoned() noexcept
    {
        for(;;)
        {
            work_item w;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                w = pop();
                if(!w)
                {
                    for(std::size_t i = 0; i < num_threads_; ++i)
                    {
                        if(!slots_[i].has_work.load(std::memory_order_acquire))
                            continue;
                        std::lock_guard<pool_slot_mutex> slock(slots_[i].mutex);
                        w = slots_[i].queue.pop();
                        if(slots_[i].queue.empty())
                            slots_[i].has_work.store(false, std::memory_order_relaxed);
                        if(w)
                            break;
                    }
                }
            }
            if(!w)
                return;
            w.reset();
        }
    }

    impl(std::size_t num_threads, std::string_view thread_name_prefix)
        : num_threads_(num_threads)
    {
        if(num_threads_ == 0)
            num_threads_ = std::max(
                std::thread::hardware_concurrency(), 1u);

        slots_ = std::make_unique<worker_slot[]>(num_threads_);

        // Truncate prefix to 12 chars, leaving room for up to 3-digit index.
        auto n = thread_name_prefix.copy(thread_name_prefix_, 12);
        thread_name_prefix_[n] = '\0';
    }

    void
    post(work_item&& w)
    {
        if(auto* wc = tl_current_worker; wc && wc->pool == this)
        {
            auto& slot = slots_[wc->index];
            {
                std::lock_guard<pool_slot_mutex> slock(slot.mutex);
                slot.queue.push(std::move(w));
                // seq_cst store pairs with worker's seq_cst fetch_add on idle_count_
                // before scanning slots_, avoiding atomic_thread_fence (-Wtsan).
                slot.has_work.store(true, std::memory_order_seq_cst);
            }
            if(idle_count_.load(std::memory_order_seq_cst) > 0)
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if(idle_count_.load(std::memory_order_relaxed) > 0)
                    work_cv_.notify_one();
            }
            return;
        }

        if(!started_.load(std::memory_order_acquire))
        {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if(stop_)
                {
                    // Stopped before any thread started: nothing will
                    // run it, and the destructor's drain abandons it.
                    push(std::move(w));
                    return;
                }
            }
            ensure_started();
        }
        std::lock_guard<std::mutex> lock(mutex_);
        bool const should_notify =
            idle_count_.load(std::memory_order_relaxed) > 0;
        push(std::move(w));
        // Under the lock so the pool cannot drain, join, and
        // destroy the condition variable mid-signal.
        if(should_notify)
            work_cv_.notify_one();
    }

    void
    on_work_started() noexcept
    {
        outstanding_work_.fetch_add(1, std::memory_order_acq_rel);
    }

    void
    on_work_finished() noexcept
    {
        auto n = outstanding_work_.load(std::memory_order_relaxed);
        while(n > 1)
        {
            if(outstanding_work_.compare_exchange_weak(
                n, n - 1, std::memory_order_acq_rel))
                return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        outstanding_work_.fetch_sub(1, std::memory_order_acq_rel);
        // Re-read: a concurrent on_work_started() may have raised it.
        if(outstanding_work_.load(
            std::memory_order_acquire) == 0 && joined_ && !stop_)
        {
            stop_ = true;
            stop_flag_.store(true, std::memory_order_release);
            done_cv_.notify_all();
            work_cv_.notify_all();
        }
    }

    void
    join() noexcept
    {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if(joined_)
                return;
            joined_ = true;

            if(outstanding_work_.load(
                std::memory_order_acquire) == 0)
            {
                stop_ = true;
                stop_flag_.store(true, std::memory_order_release);
                work_cv_.notify_all();
            }
            else
            {
                done_cv_.wait(lock, [this]{
                    return stop_;
                });
            }
        }

        for(auto& t : threads_)
            if(t.joinable())
                t.join();
    }

    void
    stop() noexcept
    {
        // Under the lock: the join() this releases may return and let
        // the pool be destroyed as soon as the lock is free.
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
        stop_flag_.store(true, std::memory_order_release);
        work_cv_.notify_all();
        done_cv_.notify_all();
    }

private:
    void
    ensure_started()
    {
        // Under the lock, so join() either sees every thread started
        // here or makes this start none. A joined pool still starts them:
        // join() may be waiting on work that needs them.
        std::lock_guard<std::mutex> lock(mutex_);
        if(started_.load(std::memory_order_relaxed) || stop_)
            return;
        // Start at the threads already running: if an earlier call
        // threw partway, this one adds only the missing ones.
        threads_.reserve(num_threads_);
        for(std::size_t i = threads_.size(); i < num_threads_; ++i)
            threads_.emplace_back([this, i]{ run(i); });
        started_.store(true, std::memory_order_release);
    }

    void
    run(std::size_t index)
    {
        // Build name; set_current_thread_name truncates to platform limits.
        char name[16];
        std::snprintf(name, sizeof(name), "%s%zu", thread_name_prefix_, index);
        set_current_thread_name(name);

        // Mark this thread as a worker of this pool so dispatch()
        // can symmetric-transfer when called from within pool work
        // and post() can route to this worker's local slot.
        worker_context const wc{this, index};
        struct scoped_pool
        {
            worker_context const* prev;
            explicit scoped_pool(worker_context const* p) noexcept
                : prev(std::exchange(tl_current_worker, p))
            {
            }
            ~scoped_pool() noexcept { tl_current_worker = prev; }
        } guard(&wc);

        auto& my_slot = slots_[index];
        unsigned tick = 0;

        for(;;)
        {
            if(stop_flag_.load(std::memory_order_acquire))
                return;

            work_item w;
            if((++tick & 7u) == 0 &&
               global_has_work_.load(std::memory_order_acquire))
            {
                std::lock_guard<std::mutex> lock(mutex_);
                w = pop();
            }

            if(!w && my_slot.has_work.load(std::memory_order_acquire))
            {
                std::lock_guard<pool_slot_mutex> slock(my_slot.mutex);
                w = my_slot.queue.pop();
                if(my_slot.queue.empty())
                    my_slot.has_work.store(false, std::memory_order_relaxed);
            }

            if(!w)
            {
                std::unique_lock<std::mutex> lock(mutex_);
                for(;;)
                {
                    if(stop_)
                        return;
                    w = pop();
                    if(w)
                        break;
                    idle_count_.fetch_add(1, std::memory_order_seq_cst);
                    for(std::size_t k = 0; k < num_threads_; ++k)
                    {
                        auto& slot = slots_[(index + k) % num_threads_];
                        if(!slot.has_work.load(std::memory_order_seq_cst))
                            continue;
                        std::lock_guard<pool_slot_mutex> slock(slot.mutex);
                        w = slot.queue.pop();
                        if(slot.queue.empty())
                            slot.has_work.store(false, std::memory_order_relaxed);
                        if(w)
                            break;
                    }
                    if(w)
                    {
                        idle_count_.fetch_sub(1, std::memory_order_relaxed);
                        break;
                    }
                    work_cv_.wait(lock);
                    idle_count_.fetch_sub(1, std::memory_order_relaxed);
                }
            }

            if(w)
                w.resume();
        }
    }
};

//------------------------------------------------------------------------------

thread_pool::
~thread_pool()
{
    impl_->stop();
    impl_->join();
    shutdown();
    impl_->drain_abandoned();
    destroy();
    impl_->drain_abandoned();
    delete impl_;
}

thread_pool::
thread_pool(std::size_t num_threads, std::string_view thread_name_prefix)
    : execution_context(this)
    , impl_(nullptr)
{
    this->set_frame_allocator(std::allocator<void>{});
    impl_ = new impl(num_threads, thread_name_prefix);
}

void
thread_pool::
join() noexcept
{
    impl_->join();
}

void
thread_pool::
stop() noexcept
{
    impl_->stop();
}

//------------------------------------------------------------------------------

thread_pool::executor_type
thread_pool::
get_executor() const noexcept
{
    return executor_type(
        const_cast<thread_pool&>(*this));
}

void
thread_pool::executor_type::
on_work_started() const noexcept
{
    pool_->impl_->on_work_started();
}

void
thread_pool::executor_type::
on_work_finished() const noexcept
{
    pool_->impl_->on_work_finished();
}

void
thread_pool::executor_type::
post(work_item&& w) const
{
    pool_->impl_->post(std::move(w));
}

bool
thread_pool::executor_type::
running_in_this_thread() const noexcept
{
    return pool_->impl_->running_in_this_thread();
}

} // capy
} // boost
