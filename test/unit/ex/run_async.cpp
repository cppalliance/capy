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
#include <boost/capy/ex/run_async.hpp>

#include <boost/capy/task.hpp>
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/thread_pool.hpp>
#include <boost/capy/ex/this_coro.hpp>

#include "test_helpers.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory_resource>
#include <memory>
#include <new>
#include <optional>
#include <queue>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#include <sys/wait.h>
#endif

/*
    Implementation Notes for run_async
    ==================================

    run_async launches lazy task<T> coroutines for execution. It uses a
    trampoline coroutine allocated BEFORE the task (via C++17 postfix
    evaluation) and a type-erased invoke_fn to bridge handler invocation
    without knowing T at trampoline creation time.

    Design Constraints:

 1. Internal parent coroutine - Trampoline serves as the parent
 2. Creation order - Trampoline allocated before task (C++17 postfix)
 3. Control flow - Task final_suspends → trampoline regains control
 4. Handler invocation - Via type-erased invoke_fn
 5. Destruction order - LIFO: task destroyed first, trampoline last
 6. Dispatcher resumption - Task resumed via ex_(task_h)
 7. Allocator ignored - Stored but unused (placeholder for future)
 8. Stop token propagation - Passed to task's promise
*/

namespace boost {
namespace capy {
namespace {

//----------------------------------------------------------
// Test Executors
//----------------------------------------------------------

/// Synchronous executor - executes inline.
struct inline_test_executor
{
    int* dispatch_count_ = nullptr;
    test_io_context* ctx_ = nullptr;
    static test_io_context default_ctx_;

    inline_test_executor() = default;

    explicit inline_test_executor(int& count)
        : dispatch_count_(&count)
    {
    }

    bool operator==(inline_test_executor const& other) const noexcept
    {
        return dispatch_count_ == other.dispatch_count_;
    }

    execution_context& context() const noexcept
    {
        return ctx_ ? *ctx_ : default_ctx_;
    }

    void on_work_started() const noexcept {}
    void on_work_finished() const noexcept {}

    std::coroutine_handle<> dispatch(coro_chain&& c) const
    {
        if(dispatch_count_)
            ++(*dispatch_count_);
        return c.release_handle();
    }

    void post(work_item&& w) const
    {
        w.resume();
    }
};

test_io_context inline_test_executor::default_ctx_;

static_assert(Executor<inline_test_executor>);

/// Queuing executor - queues for manual execution.
struct queue_executor
{
    std::queue<work_item>* queue_;
    test_io_context* ctx_ = nullptr;
    static test_io_context default_ctx_;

    explicit queue_executor(std::queue<work_item>& q)
        : queue_(&q)
    {
    }

    bool operator==(queue_executor const& other) const noexcept
    {
        return queue_ == other.queue_;
    }

    execution_context& context() const noexcept
    {
        return ctx_ ? *ctx_ : default_ctx_;
    }

    void on_work_started() const noexcept {}
    void on_work_finished() const noexcept {}

    std::coroutine_handle<> dispatch(coro_chain&& c) const
    {
        queue_->push(std::move(c));
        return std::noop_coroutine();
    }

    void post(work_item&& w) const
    {
        queue_->push(std::move(w));
    }
};

test_io_context queue_executor::default_ctx_;

static_assert(Executor<queue_executor>);

} // namespace
} // namespace capy
} // namespace boost

#include "test/unit/custom_task.hpp"

namespace boost {
namespace capy {

using test::custom_task;

//----------------------------------------------------------
// run_async Tests
//----------------------------------------------------------

// Counts outstanding work; dispatch and post always throw.
struct refusing_executor
{
    int* work_;

    bool operator==(refusing_executor const& other) const noexcept
    {
        return work_ == other.work_;
    }

    test_io_context& context() const noexcept
    {
        return default_test_io_context();
    }

    void on_work_started() const noexcept { ++*work_; }
    void on_work_finished() const noexcept { --*work_; }

    std::coroutine_handle<> dispatch(coro_chain&&) const
    {
        throw_test_exception("dispatch");
    }

    void post(work_item&&) const
    {
        throw_test_exception("post");
    }
};

BOOST_CAPY_NOINLINE
task<>
make_throwing_task()
{
    static volatile bool always = true;
    if(always)
        throw_test_exception("argument");
    return []() -> task<> { co_return; }();
}

// Gives exactly the alignment requested and no more: a block asked
// for less than frame_alignment starts that many bytes past a
// frame_alignment boundary.
struct skew_resource : std::pmr::memory_resource
{
    static std::size_t skew(std::size_t align) noexcept
    {
        return align < detail::frame_alignment ? align : 0;
    }

    void* do_allocate(std::size_t n, std::size_t align) override
    {
        auto* raw = static_cast<char*>(::operator new(
            n + detail::frame_alignment,
            std::align_val_t(detail::frame_alignment)));
        return raw + skew(align);
    }

    void do_deallocate(
        void* p, std::size_t, std::size_t align) override
    {
        ::operator delete(
            static_cast<char*>(p) - skew(align),
            std::align_val_t(detail::frame_alignment));
    }

    bool do_is_equal(
        std::pmr::memory_resource const& other) const noexcept override
    {
        return this == &other;
    }
};

// Where copies of overaligned_allocator were constructed, and the
// blocks it handed out.
inline std::vector<std::uintptr_t> allocator_copies;
inline std::vector<std::pair<std::uintptr_t, std::size_t>>
    allocator_blocks;

// An allocator as aligned as a frame, over std::allocator.
template<class T>
struct overaligned_allocator
{
    using value_type = T;

    // As wide as its alignment, so there is no padding for MSVC to
    // warn about (C4324). Never read, and left uninitialized so a
    // misaligned copy is recorded rather than faulting on an aligned
    // store.
    alignas(detail::frame_alignment)
        unsigned char tag_[detail::frame_alignment];

    overaligned_allocator() noexcept { check(); }

    overaligned_allocator(overaligned_allocator const&) noexcept
    {
        check();
    }

    template<class U>
    overaligned_allocator(overaligned_allocator<U> const&) noexcept
    {
        check();
    }

    overaligned_allocator&
    operator=(overaligned_allocator const&) = default;

    T* allocate(std::size_t n)
    {
        T* p = std::allocator<T>{}.allocate(n);
        allocator_blocks.emplace_back(
            reinterpret_cast<std::uintptr_t>(p), n * sizeof(T));
        return p;
    }

    void deallocate(T* p, std::size_t n) noexcept
    {
        std::allocator<T>{}.deallocate(p, n);
    }

    template<class U>
    bool operator==(overaligned_allocator<U> const&) const noexcept
    {
        return true;
    }

private:
    void check()
    {
        allocator_copies.push_back(
            reinterpret_cast<std::uintptr_t>(this));
    }
};

// Records the address of every block it hands out.
struct address_log : std::pmr::memory_resource
{
    std::pmr::memory_resource* upstream;
    std::vector<std::uintptr_t> addresses;

    explicit address_log(std::pmr::memory_resource* up) noexcept
        : upstream(up)
    {
    }

    void* do_allocate(std::size_t n, std::size_t align) override
    {
        void* p = upstream->allocate(n, align);
        addresses.push_back(reinterpret_cast<std::uintptr_t>(p));
        return p;
    }

    void do_deallocate(
        void* p, std::size_t n, std::size_t align) override
    {
        upstream->deallocate(p, n, align);
    }

    bool do_is_equal(
        std::pmr::memory_resource const& other) const noexcept override
    {
        return this == &other;
    }
};

// Scrubs freed storage with 0xFE so any use-after-free through a
// destroyed embedded frame_memory_resource faults deterministically.
template<class T>
struct poisoning_allocator
{
    using value_type = T;

    alloc_counts* c;

    ~poisoning_allocator()
    {
        --c->live;
    }

    explicit poisoning_allocator(alloc_counts& counts) noexcept
        : c(&counts)
    {
        ++c->live;
    }

    poisoning_allocator(poisoning_allocator const& o) noexcept
        : c(o.c)
    {
        ++c->live;
    }

    template<class U>
    poisoning_allocator(poisoning_allocator<U> const& o) noexcept
        : c(o.c)
    {
        ++c->live;
    }

    poisoning_allocator& operator=(poisoning_allocator const&) = default;

    T* allocate(std::size_t n)
    {
        ++c->allocs;
        return static_cast<T*>(::operator new(n * sizeof(T)));
    }

    void deallocate(T* p, std::size_t n) noexcept
    {
        ++c->deallocs;
        if(c->live.load() == 0)
            ++c->late;
        std::memset(p, 0xFE, n * sizeof(T));
        ::operator delete(p);
    }

    template<class U>
    bool operator==(poisoning_allocator<U> const& o) const noexcept
    {
        return c == o.c;
    }
};

BOOST_CAPY_NOINLINE
task<>
make_followup_task(int v)
{
    volatile int local = v;
    (void)local;
    co_return;
}

struct run_async_test
{
    // A task drained before it starts tears down like a parked one:
    // the completion handlers are destroyed without being called, and
    // its frame is freed.
    void testTaskDrainedBeforeStart()
    {
        alloc_counts st;
        int task_down = 0, handler_down = 0;
        {
            std::queue<work_item> q;
            queuing_executor ex(q);
            auto probe = [](destroy_count_t) -> task<void> { co_return; };
            run_async(ex, counting_allocator<std::byte>(st),
                [d = destroy_count_t(handler_down)] { BOOST_TEST(false); },
                [](std::exception_ptr) { BOOST_TEST(false); })(
                probe(destroy_count_t(task_down)));
            BOOST_TEST_EQ(q.size(), 1u);
            auto h = std::move(q.front());
            q.pop();
            h.reset();
            pump(q);
        }
        BOOST_TEST_EQ(task_down, 1);
        BOOST_TEST_EQ(handler_down, 1);
        BOOST_TEST(st.balanced());
    }

    // The same through a memory_resource the caller owns: the task's
    // frame is freed before the handlers, which go with the launch.
    void testTaskDrainedBeforeStartWithResource()
    {
        int task_down = 0, handler_down = 0;
        lease_resource mr;
        {
            std::queue<work_item> q;
            queuing_executor ex(q);
            auto probe = [](destroy_count_t) -> task<void> { co_return; };
            run_async(ex, &mr,
                [d = destroy_count_t(handler_down), l = lease(mr)]
                {
                    BOOST_TEST(false);
                },
                [](std::exception_ptr) { BOOST_TEST(false); })(
                probe(destroy_count_t(task_down)));
            BOOST_TEST_EQ(q.size(), 1u);
            auto h = std::move(q.front());
            q.pop();
            h.reset();
            pump(q);
        }
        BOOST_TEST_EQ(task_down, 1);
        BOOST_TEST_EQ(handler_down, 1);
        BOOST_TEST(mr.allocs.load() > 1);
        BOOST_TEST_EQ(mr.allocs.load(), mr.deallocs.load());
        BOOST_TEST_EQ(mr.late.load(), 1); // the launch's own frame
    }

    //----------------------------------------------------------
    // Basic Functionality
    //----------------------------------------------------------

    static task<int>
    returns_int()
    {
        co_return 42;
    }

    static task<void>
    returns_void()
    {
        co_return;
    }

    static task<std::string>
    returns_string()
    {
        co_return "hello";
    }

    void
    testNoHandlers()
    {
        // Fire and forget - result discarded
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        
        run_async(d)(returns_int());
        BOOST_TEST_EQ(dispatch_count, 1);
    }

    void
    testResultHandler()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        int result = 0;

        run_async(d, [&](int v) { result = v; })(returns_int());

        BOOST_TEST_EQ(result, 42);
        BOOST_TEST_EQ(dispatch_count, 1);
    }

    void
    testValueAllocator()
    {
        // The value-type allocator overload wraps the allocator in a
        // frame_memory_resource and uses the allocating trampoline.
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        int result = 0;

        run_async(d, std::allocator<std::byte>{},
            [&](int v) { result = v; })(returns_int());

        BOOST_TEST_EQ(result, 42);
        BOOST_TEST_EQ(dispatch_count, 1);
    }

    void
    testValueAllocatorAlignsFrames()
    {
        // A byte allocator over a resource that gives no more
        // alignment than it is asked for: the trampoline's frame and
        // the task's are both aligned for any frame.
        skew_resource skewed;
        address_log log(&skewed);
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        int result = 0;

        run_async(d, std::pmr::polymorphic_allocator<std::byte>(&log),
            [&](int v) { result = v; })(returns_int());

        BOOST_TEST_EQ(result, 42);
        BOOST_TEST(log.addresses.size() >= 2);
        for(auto a : log.addresses)
            BOOST_TEST_EQ(a % detail::frame_alignment, 0u);
    }

    void
    testMemoryResourceAlignsFrames()
    {
        // The same through a memory_resource*: the trampoline's frame
        // and the task's ask for, and get, a frame's alignment.
        skew_resource skewed;
        address_log log(&skewed);
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        int result = 0;

        run_async(d, &log, [&](int v) { result = v; })(returns_int());

        BOOST_TEST_EQ(result, 42);
        BOOST_TEST(log.addresses.size() >= 2);
        for(auto a : log.addresses)
            BOOST_TEST_EQ(a % detail::frame_alignment, 0u);
    }

    void
    testValueAllocatorStoredAligned()
    {
        // The trampoline keeps copies of the allocator in its own
        // block; each is aligned for the allocator's type. Copies
        // outside the block are the compiler's: MSVC on ARM64 places
        // some by-value parameters of this type at 8-byte alignment.
        allocator_copies.clear();
        allocator_blocks.clear();
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        int result = 0;

        run_async(d, overaligned_allocator<std::byte>{},
            [&](int v) { result = v; })(returns_int());

        BOOST_TEST_EQ(result, 42);
        int in_block = 0;
        for(auto copy : allocator_copies)
            for(auto [base, size] : allocator_blocks)
                if(copy >= base && copy < base + size)
                {
                    ++in_block;
                    BOOST_TEST_EQ(copy % detail::frame_alignment, 0u);
                }
        BOOST_TEST(in_block > 0);
    }

    void
    testValueAllocatorException()
    {
        // Value-allocator trampoline routing a task exception to the
        // error handler.
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        bool error_called = false;

        run_async(d, std::allocator<std::byte>{},
            [&](int) { },
            [&](std::exception_ptr ep) {
                error_called = true;
                BOOST_TEST(ep != nullptr);
            })(throws_exception());

        BOOST_TEST(error_called);
    }

    void
    testVoidTaskResultHandler()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        bool called = false;

        run_async(d, [&]() { called = true; })(returns_void());

        BOOST_TEST(called);
        BOOST_TEST_EQ(dispatch_count, 1);
    }

    void
    testDualHandlers()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        int result = 0;
        bool error_called = false;

        run_async(d,
            [&](int v) { result = v; },
            [&](std::exception_ptr) { error_called = true; }
        )(returns_int());

        BOOST_TEST_EQ(result, 42);
        BOOST_TEST(!error_called);
    }

    void
    testOverloadedHandler()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        int result = 0;
        bool exception_handled = false;

        // Handler that can accept both int and exception_ptr
        auto handler = [&](auto v) {
            if constexpr(std::is_same_v<decltype(v), int>)
                result = v;
            else if constexpr(std::is_same_v<decltype(v), std::exception_ptr>)
                exception_handled = true;
        };

        run_async(d, handler)(returns_int());

        BOOST_TEST_EQ(result, 42);
        BOOST_TEST(!exception_handled);
    }

    //----------------------------------------------------------
    // Exception Handling
    //----------------------------------------------------------

    static task<int>
    throws_exception()
    {
        throw test_exception("test error");
        co_return 0;
    }

    static task<void>
    void_throws_exception()
    {
        throw test_exception("void task error");
        co_return;
    }

    // Note: a task that throws with no error handler calls std::terminate
    // (the trampoline's unhandled_exception). That path is fatal and not
    // unit-testable here; pass an error handler to observe exceptions.

#if !defined(_WIN32)
    // Death test: an exception escaping a handler must call std::terminate.
    // Run each scenario in a forked child (the child aborts); the parent
    // verifies the child did not exit normally. POSIX-only.
    void
    testTerminateOnUnhandled()
    {
        auto terminates = [](auto fn) {
            ::pid_t pid = ::fork();
            BOOST_TEST(pid >= 0);
            if(pid == 0)
            {
                // Hush the abort message; the binding satisfies freopen's
                // warn_unused_result.
                [[maybe_unused]] auto* f =
                    std::freopen("/dev/null", "w", stderr);
                fn();
                _exit(0); // reached only if no terminate happened
            }
            int status = 0;
            ::waitpid(pid, &status, 0);
            return !(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        };

        // No handler + throwing task: default handler rethrows -> terminate.
        BOOST_TEST(terminates([] {
            int dc = 0;
            inline_test_executor d(dc);
            run_async(d)(throws_exception());
        }));

        // Error handler rethrows -> escapes the handler -> terminate.
        BOOST_TEST(terminates([] {
            int dc = 0;
            inline_test_executor d(dc);
            run_async(d,
                [](int) {},
                [](std::exception_ptr ep) { std::rethrow_exception(ep); }
            )(throws_exception());
        }));
    }
#endif

    void
    testErrorHandlerReceivesException()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        bool success_called = false;
        bool error_called = false;

        run_async(d,
            [&](int) { success_called = true; },
            [&](std::exception_ptr ep) {
                error_called = true;
                BOOST_TEST(ep != nullptr);
            }
        )(throws_exception());

        BOOST_TEST(!success_called);
        BOOST_TEST(error_called);
    }

    void
    testOverloadedHandlerException()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        bool got_value = false;
        bool got_exception = false;

        // Overloaded handler
        struct {
            bool* got_value_;
            bool* got_exception_;
            void operator()(int) { *got_value_ = true; }
            void operator()(std::exception_ptr) { *got_exception_ = true; }
        } handler{&got_value, &got_exception};

        run_async(d, handler)(throws_exception());

        BOOST_TEST(!got_value);
        BOOST_TEST(got_exception);
    }

    //----------------------------------------------------------
    // Stop Token
    //----------------------------------------------------------

    static task<bool>
    check_stop_requested()
    {
        auto token = co_await this_coro::stop_token;
        co_return token.stop_requested();
    }

    void
    testStopTokenPropagation()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        bool result = true;

        std::stop_source source;
        // Don't request stop - token should not be in stopped state
        
        run_async(d, source.get_token(), [&](bool v) { result = v; })(
            check_stop_requested());

        BOOST_TEST(!result);
    }

    void
    testCancellationVisible()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        bool result = false;

        std::stop_source source;
        source.request_stop();
        
        run_async(d, source.get_token(), [&](bool v) { result = v; })(
            check_stop_requested());

        BOOST_TEST(result);
    }

    void
    testScopedCancellation()
    {
        // Three tasks on the same executor: one with a scoped stop token,
        // two with the default (empty) token. Cancelling the scoped token
        // should only affect that task, not the others.
        std::queue<work_item> queue;
        queue_executor d(queue);

        bool default_1_stopped = true;
        bool scoped_stopped = false;
        bool default_2_stopped = true;

        std::stop_source scoped_source;

        run_async(d, [&](bool v) { default_1_stopped = v; })(
            check_stop_requested());
        run_async(d, scoped_source.get_token(),
            [&](bool v) { scoped_stopped = v; })(
            check_stop_requested());
        run_async(d, [&](bool v) { default_2_stopped = v; })(
            check_stop_requested());

        BOOST_TEST_EQ(queue.size(), 3u);

        // Cancel the scoped source before draining
        scoped_source.request_stop();

        while(!queue.empty())
        {
            auto c = std::move(queue.front());
            queue.pop();
            c.resume();
        }

        BOOST_TEST(!default_1_stopped);
        BOOST_TEST(scoped_stopped);
        BOOST_TEST(!default_2_stopped);
    }

    //----------------------------------------------------------
    // Allocator Propagation
    //----------------------------------------------------------

    static task<bool>
    check_allocator_propagated()
    {
        auto* alloc = co_await this_coro::frame_allocator;
        co_return alloc != nullptr;
    }

    void
    testAllocatorPropagation()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        bool result = false;

        run_async(d, [&](bool v) { result = v; })(
            check_allocator_propagated());

        BOOST_TEST(result);
    }

    static task<void>
    set_flag(bool& flag)
    {
        flag = true;
        co_return;
    }

    void
    testDerivedResourcePointer()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        std::pmr::monotonic_buffer_resource arena;
        bool ran = false;

        run_async(d, &arena)(set_flag(ran));
        BOOST_TEST(ran);

        ran = false;
        run_async(d, std::stop_token{}, &arena)(set_flag(ran));
        BOOST_TEST(ran);

        ran = false;
        run_async(d, &arena, [&] { ran = true; })(returns_void());
        BOOST_TEST(ran);
    }

    //----------------------------------------------------------
    // Sync Dispatcher
    //----------------------------------------------------------

    void
    testSyncDispatcherBasic()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        int result = 0;

        run_async(d, [&](int v) { result = v; })(returns_int());

        BOOST_TEST_EQ(result, 42);
        BOOST_TEST_EQ(dispatch_count, 1);
    }

    static task<int>
    nested_task()
    {
        int v = co_await returns_int();
        co_return v + 1;
    }

    void
    testSyncDispatcherNested()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        int result = 0;

        run_async(d, [&](int v) { result = v; })(nested_task());

        BOOST_TEST_EQ(result, 43);
    }

    void
    testSyncDispatcherException()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        bool error_called = false;

        run_async(d,
            [](int) {},
            [&](std::exception_ptr) { error_called = true; }
        )(throws_exception());

        BOOST_TEST(error_called);
    }

    //----------------------------------------------------------
    // Async Dispatcher (using queue)
    //----------------------------------------------------------

    void
    testAsyncDispatcherBasic()
    {
        std::queue<work_item> queue;
        queue_executor d(queue);
        int result = 0;

        run_async(d, [&](int v) { result = v; })(returns_int());

        // Not called yet
        BOOST_TEST_EQ(result, 0);
        BOOST_TEST_EQ(queue.size(), 1u);

        // Execute the queued work
        while(!queue.empty())
        {
            auto c = std::move(queue.front());
            queue.pop();
            c.resume();
        }

        BOOST_TEST_EQ(result, 42);
    }

    void
    testAsyncDispatcherMultiple()
    {
        std::queue<work_item> queue;
        queue_executor d(queue);
        int sum = 0;

        run_async(d, [&](int v) { sum += v; })(returns_int());
        run_async(d, [&](int v) { sum += v; })(returns_int());
        run_async(d, [&](int v) { sum += v; })(returns_int());

        BOOST_TEST_EQ(sum, 0);
        BOOST_TEST_EQ(queue.size(), 3u);

        // Execute all
        while(!queue.empty())
        {
            auto c = std::move(queue.front());
            queue.pop();
            c.resume();
        }

        BOOST_TEST_EQ(sum, 126);
    }

    //----------------------------------------------------------
    // Handler Types
    //----------------------------------------------------------

    static void
    free_function_handler(int v)
    {
        (void)v;
    }

    void
    testLambdaHandlers()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        int result = 0;

        auto lambda = [&result](int v) { result = v; };
        run_async(d, lambda)(returns_int());

        BOOST_TEST_EQ(result, 42);
    }

    void
    testGenericLambda()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        int result = 0;

        run_async(d, [&result](auto v) {
            if constexpr(std::is_same_v<decltype(v), int>)
                result = v;
        })(returns_int());

        BOOST_TEST_EQ(result, 42);
    }

    void
    testStatefulHandlers()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        
        struct counter
        {
            int count = 0;
            void operator()(int v) { count += v; }
        };

        counter c;
        run_async(d, std::ref(c))(returns_int());

        BOOST_TEST_EQ(c.count, 42);
    }

    //----------------------------------------------------------
    // Edge Cases
    //----------------------------------------------------------

    static task<int>
    immediate_return()
    {
        co_return 99;
    }

    void
    testImmediateCompletion()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        int result = 0;

        run_async(d, [&](int v) { result = v; })(immediate_return());

        BOOST_TEST_EQ(result, 99);
    }

    void
    testEmptyStopToken()
    {
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        int result = 0;

        // Default-constructed stop_token
        run_async(d, std::stop_token{}, [&](int v) { result = v; })(
            returns_int());

        BOOST_TEST_EQ(result, 42);
    }

    //----------------------------------------------------------
    // Custom Task Type (proves ContextRunnable genericity)
    //----------------------------------------------------------

    static custom_task<int>
    custom_returns_int()
    {
        co_return 123;
    }

    static custom_task<void>
    custom_returns_void()
    {
        co_return;
    }

    void
    testCustomTaskType()
    {
        // Proves run_async works with any ContextRunnable, not just capy::task
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        int result = 0;

        run_async(d, [&](int v) { result = v; })(custom_returns_int());

        BOOST_TEST_EQ(result, 123);
        BOOST_TEST_EQ(dispatch_count, 1);
    }

    void
    testCustomTaskTypeVoid()
    {
        // Proves run_async works with void custom tasks
        int dispatch_count = 0;
        inline_test_executor d(dispatch_count);
        bool called = false;

        run_async(d, [&]() { called = true; })(custom_returns_void());

        BOOST_TEST(called);
        BOOST_TEST_EQ(dispatch_count, 1);
    }

    //----------------------------------------------------------

    // A dispatch that throws gives the task back destroyed, leaving no
    // work outstanding.
    BOOST_CAPY_MSVC_WARNING_PUSH
    BOOST_CAPY_MSVC_WARNING_DISABLE(4702)
    void
    testDispatchThrows()
    {
        int work = 0;
        int down = 0;
        auto t = [](destroy_count_t) -> task<> { co_return; }(
            destroy_count_t(down));
        BOOST_TEST_THROWS(
            run_async(refusing_executor{&work})(std::move(t)),
            test_exception);
        BOOST_TEST_EQ(work, 0);
        BOOST_TEST_EQ(down, 1);
    }

    // A task argument that throws leaves no work outstanding.
    void
    testTaskArgumentThrows()
    {
        int work = 0;
        BOOST_TEST_THROWS(
            run_async(refusing_executor{&work})(make_throwing_task()),
            test_exception);
        BOOST_TEST_EQ(work, 0);
    }
    BOOST_CAPY_MSVC_WARNING_POP

    void
    run()
    {
        // Basic Functionality
        testNoHandlers();
        testDispatchThrows();
        testTaskArgumentThrows();
        testValueAllocator();
        testValueAllocatorAlignsFrames();
        testValueAllocatorStoredAligned();
        testMemoryResourceAlignsFrames();
        testValueAllocatorException();
        testResultHandler();
        testVoidTaskResultHandler();
        testDualHandlers();
        testOverloadedHandler();

        // Exception Handling
#if !defined(_WIN32)
        testTerminateOnUnhandled();
#endif
        testErrorHandlerReceivesException();
        testOverloadedHandlerException();

        // Stop Token
        testStopTokenPropagation();
        testCancellationVisible();
        testScopedCancellation();

        // Allocator Propagation
        testAllocatorPropagation();
        testDerivedResourcePointer();

        // Sync Dispatcher
        testSyncDispatcherBasic();
        testSyncDispatcherNested();
        testSyncDispatcherException();

        // Async Dispatcher
        testAsyncDispatcherBasic();
        testAsyncDispatcherMultiple();

        // Handler Types
        testLambdaHandlers();
        testGenericLambda();
        testStatefulHandlers();

        // Edge Cases
        testImmediateCompletion();
        testEmptyStopToken();

        // Custom Task Type
        testCustomTaskType();
        testCustomTaskTypeVoid();
        testTaskDrainedBeforeStart();
        testTaskDrainedBeforeStartWithResource();
        testHandlerCreatedTaskOutlivesLaunch();
    }

    void
    testHandlerCreatedTaskOutlivesLaunch()
    {
        // 1. Synchronous value-allocator completion + outer TLS preservation
        {
            lease_resource outer_sentinel;
            set_current_frame_allocator(&outer_sentinel);
            struct reset_tls
            {
                ~reset_tls() noexcept { set_current_frame_allocator(nullptr); }
            } guard;

            std::unique_ptr<task<>> next;
            std::pmr::memory_resource* seen = std::pmr::new_delete_resource();
            alloc_counts counts;
            {
                int dc = 0;
                inline_test_executor ex(dc);
                run_async(ex, poisoning_allocator<std::byte>(counts),
                    [&](int v) {
                        seen = get_current_frame_allocator();
                        next = std::make_unique<task<>>(make_followup_task(v));
                    })([]() -> task<int> { co_return 42; }());
                BOOST_TEST(get_current_frame_allocator() == &outer_sentinel);
            }
            BOOST_TEST(seen == nullptr);
            BOOST_TEST_EQ(counts.live.load(), 0);
            BOOST_TEST(counts.balanced());
            next.reset();
            BOOST_TEST(counts.balanced());
        }

        // 2. Queued value-allocator completion (value and exception handlers)
        {
            std::unique_ptr<task<>> next_val;
            std::unique_ptr<task<>> next_err;
            std::pmr::memory_resource* seen_val = std::pmr::new_delete_resource();
            std::pmr::memory_resource* seen_err = std::pmr::new_delete_resource();
            alloc_counts counts;
            {
                std::queue<work_item> q;
                queuing_executor ex(q);
                run_async(ex, poisoning_allocator<std::byte>(counts),
                    [&](int v) {
                        seen_val = get_current_frame_allocator();
                        next_val = std::make_unique<task<>>(make_followup_task(v));
                    })([]() -> task<int> { co_return 7; }());
                run_async(ex, poisoning_allocator<std::byte>(counts),
                    [](int) { BOOST_TEST(false); },
                    [&](std::exception_ptr) {
                        seen_err = get_current_frame_allocator();
                        next_err = std::make_unique<task<>>(make_followup_task(9));
                    })([]() -> task<int> {
                        throw_test_exception("boom");
                        co_return 0;
                    }());
                pump(q);
            }
            BOOST_TEST(seen_val == nullptr);
            BOOST_TEST(seen_err == nullptr);
            BOOST_TEST_EQ(counts.live.load(), 0);
            BOOST_TEST(counts.balanced());
            next_val.reset();
            next_err.reset();
            BOOST_TEST(counts.balanced());
        }

        // 3. Scoped memory_resource* overload: lease ends when launch completes
        {
            std::unique_ptr<task<>> next;
            std::pmr::memory_resource* seen = std::pmr::new_delete_resource();
            lease_resource mr;
            {
                std::queue<work_item> q;
                queuing_executor ex(q);
                run_async(ex, &mr,
                    [&](int v) {
                        seen = get_current_frame_allocator();
                        next = std::make_unique<task<>>(make_followup_task(v));
                    })([]() -> task<int> { co_return 11; }());
                pump(q);
                mr.leased.store(false);
            }
            BOOST_TEST(seen == nullptr);
            BOOST_TEST(mr.balanced());
            next.reset();
            BOOST_TEST(mr.balanced());
        }

        // 4. Default thread_pool overload: pool destroyed before followup task
        {
            std::unique_ptr<task<>> next;
            std::pmr::memory_resource* seen = std::pmr::new_delete_resource();
            {
                thread_pool pool(1);
                run_async(pool.get_executor(),
                    [&](int v) {
                        seen = get_current_frame_allocator();
                        next = std::make_unique<task<>>(make_followup_task(v));
                    })([]() -> task<int> { co_return 13; }());
                pool.join();
            }
            BOOST_TEST(seen == nullptr);
            next.reset();
        }
    }
};

TEST_SUITE(
    run_async_test,
    "boost.capy.ex.run_async");

} // namespace capy
} // namespace boost
