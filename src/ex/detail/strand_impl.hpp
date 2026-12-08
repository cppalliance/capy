//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_SRC_EX_DETAIL_STRAND_IMPL_HPP
#define BOOST_CAPY_SRC_EX_DETAIL_STRAND_IMPL_HPP

#include "src/ex/detail/strand_queue.hpp"
#include <boost/capy/detail/config.hpp>
#include <boost/capy/detail/intrusive.hpp>
#include <boost/capy/ex/detail/strand_service.hpp>
#include <boost/capy/ex/work.hpp>
#include <atomic>
#include <memory>
#include <mutex>
#include <version>

namespace boost {
namespace capy {
namespace detail {

class strand_service_impl;
struct strand_service_state;

#if defined(_WIN32)
# define BOOST_CAPY_STRAND_SRWLOCK 1
# define BOOST_CAPY_STRAND_SLIM_MUTEX 0

class strand_srw_mutex
{
    void* ptr_{nullptr}; // layout-identical to SRWLOCK (SRWLOCK_INIT == {nullptr})
public:
    void lock() noexcept;
    void unlock() noexcept;
};
#elif defined(__cpp_lib_atomic_wait) && __cpp_lib_atomic_wait >= 201907L
# define BOOST_CAPY_STRAND_SRWLOCK 0
# define BOOST_CAPY_STRAND_SLIM_MUTEX 1

#if defined(__x86_64__) || defined(__i386__)
# define BOOST_CAPY_PAUSE() __builtin_ia32_pause()
#elif defined(__aarch64__)
# define BOOST_CAPY_PAUSE() __asm__ __volatile__("yield")
#else
# define BOOST_CAPY_PAUSE() ((void)0)
#endif

/** Lightweight 4-byte 3-state futex/atomic_wait mutex.

    0 = unlocked, 1 = locked uncontended, 2 = locked with waiters.
*/
class strand_slim_mutex
{
    std::atomic<int> state_{0};

public:
    void lock() noexcept
    {
        int expected = 0;
        if(state_.compare_exchange_strong(
            expected, 1,
            std::memory_order_acquire,
            std::memory_order_relaxed))
            return;
        lock_slow();
    }

    void unlock() noexcept
    {
        if(state_.exchange(0, std::memory_order_release) == 2)
            state_.notify_one();
    }

private:
    BOOST_CAPY_NOINLINE void lock_slow() noexcept
    {
        for(int spin = 0; spin < 64; ++spin)
        {
            if(state_.load(std::memory_order_relaxed) == 0)
            {
                int expected = 0;
                if(state_.compare_exchange_weak(
                    expected, 1,
                    std::memory_order_acquire,
                    std::memory_order_relaxed))
                    return;
            }
            BOOST_CAPY_PAUSE();
        }
        while(state_.exchange(2, std::memory_order_acquire) != 0)
            state_.wait(2, std::memory_order_relaxed);
    }
};

#else
# define BOOST_CAPY_STRAND_SRWLOCK 0
# define BOOST_CAPY_STRAND_SLIM_MUTEX 0
#endif

/** Implementation state for a single strand.

    Each strand owns one of these via intrusive refcounting.
    The intrusive_list base links this impl into the service's
    list of live impls for shutdown traversal.
    The embedded invoker_ lets the strand post itself to its inner
    executor with zero allocation.
*/
BOOST_CAPY_MSVC_WARNING_PUSH
BOOST_CAPY_MSVC_WARNING_DISABLE(4324)
struct strand_impl
    : intrusive_list<strand_impl>::node
{
    struct invoker_node : work_node
    {
        strand_impl* impl = nullptr;
    };

    alignas(strand_sbo_align) unsigned char ex_sbo_[strand_sbo_size]{};
    void* ex_ptr_ = nullptr;
    strand_executor_ops const* ex_ops_ = nullptr;

#if BOOST_CAPY_STRAND_SRWLOCK
    strand_srw_mutex mutex_;
#elif BOOST_CAPY_STRAND_SLIM_MUTEX
    strand_slim_mutex mutex_;
#else
    std::mutex mutex_;
#endif
    std::atomic<work_node*> first_{nullptr};
    strand_queue pending_;
    bool locked_ = false;

    std::atomic<std::size_t> refs_{1};
    std::atomic<strand_service_impl*> service_{nullptr};
    std::shared_ptr<strand_service_state> state_;
    invoker_node invoker_;
    std::atomic<bool>* on_destroy_ = nullptr;

    ~strand_impl();
};
BOOST_CAPY_MSVC_WARNING_POP

} // namespace detail
} // namespace capy
} // namespace boost

#endif
