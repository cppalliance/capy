//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef CAPY_EXAMPLE_BDE_MOCK_RUNTIME_HPP
#define CAPY_EXAMPLE_BDE_MOCK_RUNTIME_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory_resource>
#include <mutex>
#include <new>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace bde_demo {

// Active invariant check that remains enabled even when NDEBUG is defined.
inline void check(bool cond) noexcept
{
    if(!cond)
        std::abort();
}

// Lightweight stand-in for bslma::TestAllocator + bdlma::BufferedSequentialAllocator.
// Uses a caller-supplied stack buffer first (zero OS heap allocations while capacity lasts)
// and falls back to std::pmr::new_delete_resource() if the buffer is exhausted.
class counting_pmr_arena final : public std::pmr::memory_resource
{
    std::byte* buf_ = nullptr;
    std::size_t cap_ = 0;
    std::size_t offset_ = 0;
    mutable std::mutex mtx_;

    std::atomic<std::size_t> allocs_{0};
    std::atomic<std::size_t> deallocs_{0};
    std::atomic<std::size_t> in_use_{0};
    std::atomic<std::size_t> bytes_in_use_{0};
    std::atomic<std::size_t> peak_bytes_{0};
    std::atomic<std::size_t> heap_fallbacks_{0};

    bool in_buffer(void const* p) const noexcept
    {
        auto addr = reinterpret_cast<std::uintptr_t>(p);
        auto begin = reinterpret_cast<std::uintptr_t>(buf_);
        auto end = begin + cap_;
        return buf_ != nullptr && addr >= begin && addr < end;
    }

    void record_alloc(std::size_t bytes) noexcept
    {
        allocs_.fetch_add(1, std::memory_order_relaxed);
        in_use_.fetch_add(1, std::memory_order_relaxed);
        auto cur = bytes_in_use_.fetch_add(bytes, std::memory_order_relaxed) + bytes;
        auto prev = peak_bytes_.load(std::memory_order_relaxed);
        while(cur > prev && !peak_bytes_.compare_exchange_weak(
            prev, cur, std::memory_order_relaxed))
        {
        }
    }

protected:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override
    {
        std::size_t const align = alignment > 0 ? alignment : alignof(std::max_align_t);
        std::size_t const sz = bytes > 0 ? bytes : 1;

        {
            std::lock_guard<std::mutex> lk(mtx_);
            if(buf_ != nullptr)
            {
                auto base = reinterpret_cast<std::uintptr_t>(buf_ + offset_);
                auto mask = static_cast<std::uintptr_t>(align - 1);
                auto aligned = (base + mask) & ~mask;
                std::size_t pad = static_cast<std::size_t>(aligned - base);
                if(offset_ + pad <= cap_ && sz <= cap_ - (offset_ + pad))
                {
                    offset_ += pad + sz;
                    record_alloc(sz);
                    return reinterpret_cast<void*>(aligned);
                }
            }
        }

        heap_fallbacks_.fetch_add(1, std::memory_order_relaxed);
        void* p = std::pmr::new_delete_resource()->allocate(sz, align);
        record_alloc(sz);
        return p;
    }

    void do_deallocate(void* p, std::size_t bytes, std::size_t alignment) noexcept override
    {
        if(!p)
            return;
        std::size_t const align = alignment > 0 ? alignment : alignof(std::max_align_t);
        std::size_t const sz = bytes > 0 ? bytes : 1;
        deallocs_.fetch_add(1, std::memory_order_relaxed);
        in_use_.fetch_sub(1, std::memory_order_relaxed);
        bytes_in_use_.fetch_sub(sz, std::memory_order_relaxed);

        if(!in_buffer(p))
            std::pmr::new_delete_resource()->deallocate(p, sz, align);
    }

    bool do_is_equal(std::pmr::memory_resource const& other) const noexcept override
    {
        return this == &other;
    }

public:
    counting_pmr_arena() noexcept = default;

    counting_pmr_arena(void* buffer, std::size_t capacity) noexcept
        : buf_(static_cast<std::byte*>(buffer))
        , cap_(capacity)
    {
    }

    counting_pmr_arena(counting_pmr_arena const&) = delete;
    counting_pmr_arena& operator=(counting_pmr_arena const&) = delete;

    std::size_t allocs() const noexcept
    {
        return allocs_.load(std::memory_order_relaxed);
    }

    std::size_t deallocs() const noexcept
    {
        return deallocs_.load(std::memory_order_relaxed);
    }

    std::size_t in_use() const noexcept
    {
        return in_use_.load(std::memory_order_relaxed);
    }

    std::size_t bytes_in_use() const noexcept
    {
        return bytes_in_use_.load(std::memory_order_relaxed);
    }

    std::size_t peak_bytes() const noexcept
    {
        return peak_bytes_.load(std::memory_order_relaxed);
    }

    std::size_t heap_fallbacks() const noexcept
    {
        return heap_fallbacks_.load(std::memory_order_relaxed);
    }
};

// Lightweight stand-in for bdlmt::ThreadPool / bmqex::Executor.
// Models a copyable-callable std::function<void()> FIFO worker pool whose
// shutdown() drops unexecuted jobs immediately by clearing the queue.
class callback_thread_pool
{
    std::mutex mtx_;
    std::condition_variable cv_;
    std::condition_variable drain_cv_;
    std::deque<std::function<void()>> queue_;
    std::vector<std::thread> workers_;
    std::size_t num_threads_;
    std::size_t active_ = 0;
    bool enabled_ = false;
    bool stop_workers_ = false;

    void worker_loop()
    {
        for(;;)
        {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lk(mtx_);
                cv_.wait(lk, [&] {
                    return stop_workers_ || !queue_.empty();
                });
                if(stop_workers_ && queue_.empty())
                    return;
                if(queue_.empty())
                    continue;
                job = std::move(queue_.front());
                queue_.pop_front();
                ++active_;
            }

            job();

            {
                std::lock_guard<std::mutex> lk(mtx_);
                --active_;
                if(queue_.empty() && active_ == 0)
                    drain_cv_.notify_all();
            }
        }
    }

public:
    explicit callback_thread_pool(std::size_t num_threads = 2)
        : num_threads_(num_threads > 0 ? num_threads : 1)
    {
    }

    callback_thread_pool(callback_thread_pool const&) = delete;
    callback_thread_pool& operator=(callback_thread_pool const&) = delete;

    ~callback_thread_pool()
    {
        shutdown();
    }

    int start()
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if(!workers_.empty())
        {
            enabled_ = true;
            return 0;
        }
        enabled_ = true;
        stop_workers_ = false;
        workers_.reserve(num_threads_);
        for(std::size_t i = 0; i < num_threads_; ++i)
            workers_.emplace_back([this] { worker_loop(); });
        return 0;
    }

    int enqueue_job(std::function<void()> job)
    {
        if(!job)
            return -1;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            if(!enabled_ || stop_workers_)
                return -1;
            queue_.push_back(std::move(job));
        }
        cv_.notify_one();
        return 0;
    }

    void drain()
    {
        std::unique_lock<std::mutex> lk(mtx_);
        enabled_ = false;
        drain_cv_.wait(lk, [&] {
            return queue_.empty() && active_ == 0;
        });
        stop_workers_ = true;
        cv_.notify_all();
        auto threads = std::move(workers_);
        lk.unlock();
        for(auto& t : threads)
        {
            if(t.joinable())
                t.join();
        }
    }

    // Disables queuing, drops all pending jobs immediately (running their destructors),
    // and wakes workers without joining.
    void request_stop()
    {
        std::deque<std::function<void()>> dropped;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            enabled_ = false;
            stop_workers_ = true;
            dropped.swap(queue_);
            if(active_ == 0)
                drain_cv_.notify_all();
        }
        cv_.notify_all();
        // Destroy dropped jobs outside the lock so ~work_item() / abandon()
        // never re-enters mtx_.
        dropped.clear();
    }

    // Disables queuing, drops all pending jobs immediately (running their destructors),
    // and joins active workers.
    void shutdown()
    {
        request_stop();
        std::vector<std::thread> threads;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            threads.swap(workers_);
        }
        for(auto& t : threads)
        {
            if(t.joinable())
                t.join();
        }
    }
};

// Lightweight stand-in for ntsa::Error used in -fno-exceptions style code.
struct bde_error
{
    int code = 0;
    std::error_code ec{};

    explicit operator bool() const noexcept
    {
        return code != 0 || static_cast<bool>(ec);
    }

    static bde_error ok() noexcept
    {
        return {};
    }

    static bde_error from_ec(std::error_code e) noexcept
    {
        return bde_error{e ? e.value() : 0, e};
    }
};

} // namespace bde_demo

#endif
