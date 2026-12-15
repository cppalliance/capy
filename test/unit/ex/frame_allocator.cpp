//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/ex/frame_allocator.hpp>
#include <boost/capy/ex/frame_alloc_mixin.hpp>

#include "test_suite.hpp"

#include <coroutine>
#include <exception>
#include <limits>
#include <memory_resource>
#include <new>
#include <thread>
#include <utility>

/*
Frame Allocator System
======================

This module implements coroutine frame allocation using std::pmr::memory_resource
as the polymorphic allocator interface. The system propagates a single allocator
down the entire coroutine call tree using thread-local storage (TLS).

Allocation Flow
---------------

1. User calls run_async(ex) or run_async(ex, allocator)
2. run_async creates a run_async_wrapper which allocates run_async_op BEFORE
   the task argument is evaluated (via C++17 postfix evaluation order):
   - For default: uses ex.context().get_frame_allocator()
   - For memory_resource*: stores the pointer directly
   - For standard Allocator: wraps it in frame_memory_resource<Alloc> inside run_async_op
   - Saves outer TLS and calls set_current_frame_allocator(op->get_resource())
3. The task argument evaluates: task::promise_type (via frame_alloc_mixin /
   context_awaitable_promise_base) provides operator new/delete that read
   get_current_frame_allocator() and embed the chosen resource pointer next
   to the frame so operator delete always frees back to the same resource
4. run_async_wrapper::operator() stores the task's await_context (including
   frame_allocator) and dispatches it; ~run_async_wrapper() restores outer TLS
5. task::initial_suspend::await_resume() sets TLS from environment()->frame_allocator
6. When task awaits a child, detail::context_awaiter::await_resume() restores
   TLS from environment()->frame_allocator
7. Child tasks repeat steps 3-6, inheriting the same allocator

Key Components
--------------

get_current_frame_allocator() / set_current_frame_allocator()
    Thread-local std::pmr::memory_resource* set by launchers and awaiters
    before a child frame is allocated or resumed. Tasks read this in
    operator new.

frame_memory_resource<Alloc>
    Adapts a standard Allocator to memory_resource interface. Rebinds to
    frame_unit, so every block is aligned for any frame. Stored by value in
    run_async_op or run's awaitable, ensuring lifetime exceeds all tasks.

recycling_memory_resource
    Default allocator with thread-local and global pools for frame recycling.
    Accessed via get_recycling_memory_resource() which returns pointer to static.

frame_alloc_mixin & context_awaitable_promise_base
    Mixins providing:
    - operator new/delete reading get_current_frame_allocator() and saving
      the allocating resource beside the frame for operator delete
    - environment() storing await_context const* (executor, stop_token,
      frame_allocator, chain)

run_async_op / run_awaitable / run_awaitable_ex
    Launch state that:
    - Stores the allocator (wrapper or pointer) in the op/awaitable
    - Sets TLS via its wrapper before the task argument is evaluated
    - Destroys the task before freeing the launch state or frame resource

Gotchas
-------

TLS must be set before task frame allocation:
    The launch wrapper constructor sets TLS before the task argument is
    evaluated. Preconstructing a task or evaluating a co_await inside the
    task argument skips or overwrites that TLS setup.

Launch ops allocate with their configured resource:
    run_async_op allocates from the caller's chosen resource (not TLS).

TLS restoration on resume:
    After awaiting a child, the parent's TLS may have been changed by the child.
    context_awaiter::await_resume() and chain_state::resume() restore TLS from
    the active environment.

Event loops must use safe_resume or coro_chain::resume:
    Between a coroutine's await_resume (which sets TLS) and the next child
    invocation (whose operator new reads TLS), arbitrary user code runs. If
    that code resumes a coroutine from a different chain on the same thread,
    the other coroutine's await_resume overwrites TLS. Event loops and
    non-coroutine root bridges calling a raw std::coroutine_handle<>::resume()
    must use safe_resume() (or coro_chain::resume()) to save and restore TLS.

memory_resource* lifetime:
    When passing memory_resource* directly, the user is responsible for ensuring
    it outlives all tasks. This matches std::pmr conventions.

Allocator value types are safe:
    Standard Allocator types are wrapped in frame_memory_resource and stored
    in the launch op/awaitable, which is destroyed LAST (after all tasks).

Lifetime Guarantees
-------------------

Destruction order (LIFO):
1. Task completes, final_suspend returns to run_async_op
2. run_async_op invokes handlers
3. run_async_op destroys task handle (task frame freed via embedded pointer)
4. run_async_op destroys and deallocates itself last, releasing work

This guarantees frame_memory_resource<Alloc> outlives all frames it allocated.
*/

namespace boost {
namespace capy {

namespace {

struct hop_coro
{
    struct promise_type
    {
        hop_coro get_return_object()
        {
            return hop_coro{
                std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_always final_suspend() noexcept { return {}; }
        void return_void() {}
        void unhandled_exception() { std::terminate(); }
    };

    std::coroutine_handle<promise_type> h_;

    ~hop_coro()
    {
        if(h_)
            h_.destroy();
    }

    hop_coro(hop_coro&& o) noexcept
        : h_(std::exchange(o.h_, nullptr))
    {
    }

    hop_coro& operator=(hop_coro&&) = delete;
    hop_coro(hop_coro const&) = delete;

private:
    explicit hop_coro(std::coroutine_handle<promise_type> h)
        : h_(h)
    {
    }
};

// Sets the frame allocator, suspends, then sets it again after
// being resumed, possibly on another thread.
hop_coro
make_hop(
    std::pmr::memory_resource* before,
    std::pmr::memory_resource* after)
{
    set_current_frame_allocator(before);
    co_await std::suspend_always{};
    set_current_frame_allocator(after);
}

// Reads TLS before suspending, then reads and writes TLS after
// resuming on a different thread while the first thread is still alive.
hop_coro
make_read_write_hop(
    std::pmr::memory_resource* after,
    std::pmr::memory_resource*& observed_before,
    std::pmr::memory_resource*& observed_after_resume)
{
    observed_before = get_current_frame_allocator();
    co_await std::suspend_always{};
    observed_after_resume = get_current_frame_allocator();
    set_current_frame_allocator(after);
}

// Performs repeated TLS reads and writes across multiple thread-hopping
// suspensions so an optimizer cannot cache the TLS slot address.
hop_coro
make_multi_hop(
    std::pmr::memory_resource* w1,
    std::pmr::memory_resource* w2,
    std::pmr::memory_resource* w3,
    std::pmr::memory_resource*& obs1,
    std::pmr::memory_resource*& obs2,
    std::pmr::memory_resource*& obs3)
{
    obs1 = get_current_frame_allocator();
    set_current_frame_allocator(w1);
    co_await std::suspend_always{};
    obs2 = get_current_frame_allocator();
    set_current_frame_allocator(w2);
    co_await std::suspend_always{};
    obs3 = get_current_frame_allocator();
    set_current_frame_allocator(w3);
}

// Runs to completion without an owner, so the test needs no handle
// besides the one a parking_lot holds.
struct eager_coro
{
    struct promise_type
    {
        eager_coro get_return_object() noexcept { return {}; }
        std::suspend_never initial_suspend() noexcept { return {}; }
        std::suspend_never final_suspend() noexcept { return {}; }
        void return_void() {}
        void unhandled_exception() { std::terminate(); }
    };
};

struct parking_lot
{
    std::coroutine_handle<> h;

    BOOST_CAPY_NOINLINE void
    park(std::coroutine_handle<> c)
    {
        h = c;
    }
};

struct park_awaitable
{
    parking_lot* lot;

    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> h) { lot->park(h); }
    void await_resume() const noexcept {}
};

BOOST_CAPY_NOINLINE std::pmr::memory_resource*
outlined_frame_allocator() noexcept
{
    return get_current_frame_allocator();
}

// A TLS read at the head of a loop lets loop rotation hoist its address
// above the first suspension (llvm/llvm-project#81937).
eager_coro
make_loop_read_hop(
    parking_lot* lot,
    std::pmr::memory_resource** inlined,
    std::pmr::memory_resource** outlined,
    int n)
{
    for(int i = 0;;)
    {
        inlined[i] = get_current_frame_allocator();
        outlined[i] = outlined_frame_allocator();
        if(++i == n)
            break;
        co_await park_awaitable{lot};
    }
}

// A loop invites the optimizer to compute the TLS slot address once,
// before the loop, and reuse it after resumptions on other threads.
hop_coro
make_loop_write_hop(
    std::pmr::memory_resource* const* written,
    int n)
{
    for(int i = 0; i < n; ++i)
    {
        co_await std::suspend_always{};
        set_current_frame_allocator(written[i]);
    }
}

} // anonymous namespace

struct frame_allocator_test
{
    void
    testSetAfterResumeOnAnotherThread()
    {
        auto* before = std::pmr::null_memory_resource();
        auto* after = std::pmr::new_delete_resource();

        auto coro = make_hop(before, after);

        // The thread exits before the second resumption, so a write
        // through its slot would also land in freed storage.
        std::thread([&] { coro.h_.resume(); }).join();

        set_current_frame_allocator(nullptr);
        coro.h_.resume();
        BOOST_TEST(get_current_frame_allocator() == after);

        set_current_frame_allocator(nullptr);
    }

    void
    testGetAndSetAcrossThreadHop()
    {
        auto* t1_alloc = std::pmr::null_memory_resource();
        auto* t2_alloc = std::pmr::new_delete_resource();
        std::pmr::memory_resource* observed_before = nullptr;
        std::pmr::memory_resource* observed_after_resume = nullptr;

        auto coro = make_read_write_hop(
            t2_alloc, observed_before, observed_after_resume);

        set_current_frame_allocator(t1_alloc);
        coro.h_.resume();
        BOOST_TEST(observed_before == t1_alloc);

        std::pmr::memory_resource* t2_final = nullptr;
        std::thread([&] {
            set_current_frame_allocator(nullptr);
            coro.h_.resume();
            t2_final = get_current_frame_allocator();
            set_current_frame_allocator(nullptr);
        }).join();

        BOOST_TEST(observed_after_resume == nullptr);
        BOOST_TEST(t2_final == t2_alloc);
        BOOST_TEST(get_current_frame_allocator() == t1_alloc);
        set_current_frame_allocator(nullptr);
    }

    void
    testGetAndSetAcrossMultipleThreadHops()
    {
        std::pmr::monotonic_buffer_resource r1, r2, r3, w1, w2, w3;
        std::pmr::memory_resource* obs1 = nullptr;
        std::pmr::memory_resource* obs2 = nullptr;
        std::pmr::memory_resource* obs3 = nullptr;

        auto coro = make_multi_hop(&w1, &w2, &w3, obs1, obs2, obs3);

        set_current_frame_allocator(&r1);
        coro.h_.resume();
        BOOST_TEST(obs1 == &r1);
        BOOST_TEST(get_current_frame_allocator() == &w1);

        std::pmr::memory_resource* t2_final = nullptr;
        std::thread([&] {
            set_current_frame_allocator(&r2);
            coro.h_.resume();
            t2_final = get_current_frame_allocator();
            set_current_frame_allocator(nullptr);
        }).join();

        BOOST_TEST(obs2 == &r2);
        BOOST_TEST(t2_final == &w2);
        BOOST_TEST(get_current_frame_allocator() == &w1);

        std::pmr::memory_resource* t3_final = nullptr;
        std::thread([&] {
            set_current_frame_allocator(&r3);
            coro.h_.resume();
            t3_final = get_current_frame_allocator();
            set_current_frame_allocator(nullptr);
        }).join();

        BOOST_TEST(obs3 == &r3);
        BOOST_TEST(t3_final == &w3);
        BOOST_TEST(get_current_frame_allocator() == &w1);
        set_current_frame_allocator(nullptr);
    }

    void
    testLoopReadAcrossThreadHops()
    {
        constexpr int n = 4;
        std::pmr::monotonic_buffer_resource main_alloc, r[n];
        std::pmr::memory_resource* inlined[n] = {};
        std::pmr::memory_resource* outlined[n] = {};
        parking_lot lot;

        set_current_frame_allocator(&main_alloc);
        make_loop_read_hop(&lot, inlined, outlined, n);
        for(int i = 1; i < n; ++i)
        {
            std::thread([&] {
                set_current_frame_allocator(&r[i]);
                lot.h.resume();
                set_current_frame_allocator(nullptr);
            }).join();
        }

        BOOST_TEST(outlined[0] == &main_alloc);
        for(int i = 1; i < n; ++i)
            BOOST_TEST(outlined[i] == &r[i]);
        for(int i = 0; i < n; ++i)
            BOOST_TEST(inlined[i] == outlined[i]);
        set_current_frame_allocator(nullptr);
    }

    void
    testLoopWriteAcrossThreadHops()
    {
        constexpr int n = 4;
        std::pmr::monotonic_buffer_resource main_alloc, w[n];
        std::pmr::memory_resource* written[n];
        std::pmr::memory_resource* thread_final[n] = {};
        for(int i = 0; i < n; ++i)
            written[i] = &w[i];

        auto coro = make_loop_write_hop(written, n);

        set_current_frame_allocator(&main_alloc);
        coro.h_.resume();
        for(int i = 0; i < n; ++i)
        {
            std::thread([&] {
                set_current_frame_allocator(nullptr);
                coro.h_.resume();
                thread_final[i] = get_current_frame_allocator();
                set_current_frame_allocator(nullptr);
            }).join();
        }

        for(int i = 0; i < n; ++i)
            BOOST_TEST(thread_final[i] == &w[i]);
        BOOST_TEST(get_current_frame_allocator() == &main_alloc);
        set_current_frame_allocator(nullptr);
    }

    void
    testFrameAllocMixinNullDeleteAndOverflow()
    {
        struct S : frame_alloc_mixin {};
        struct P : detail::process_frame_mixin {};

        S::operator delete(nullptr, sizeof(S));
        P::operator delete(nullptr, sizeof(P));

        constexpr auto max_sz = (std::numeric_limits<std::size_t>::max)();
        BOOST_TEST_THROWS(
            std::ignore = S::operator new(max_sz),
            std::bad_alloc);
        BOOST_TEST_THROWS(
            std::ignore = S::operator new(
                max_sz - sizeof(std::pmr::memory_resource*) + 1),
            std::bad_alloc);
    }

    void
    run()
    {
        testSetAfterResumeOnAnotherThread();
        testGetAndSetAcrossThreadHop();
        testGetAndSetAcrossMultipleThreadHops();
        testLoopReadAcrossThreadHops();
        testLoopWriteAcrossThreadHops();
        testFrameAllocMixinNullDeleteAndOverflow();
    }
};

TEST_SUITE(frame_allocator_test, "capy.frame_allocator");

} // capy
} // boost
