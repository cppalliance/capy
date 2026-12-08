//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/async_event.hpp>
#include <boost/capy/ex/recycling_memory_resource.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/task.hpp>

#include "death_test.hpp"
#include "test_helpers.hpp"

#include <atomic>
#include <latch>
#include <thread>
#include <vector>

namespace boost {
namespace capy {

namespace {

struct use_service_key_base : execution_context::service
{
    void shutdown() override {}
};

struct use_service_key_derived_a : use_service_key_base
{
    using key_type = use_service_key_base;
    explicit use_service_key_derived_a(execution_context&) {}
};

struct use_service_key_derived_b : use_service_key_base
{
    using key_type = use_service_key_base;
    explicit use_service_key_derived_b(execution_context&) {}
};

task<>
wait_then_count(async_event& ev, int& done)
{
    std::ignore = co_await ev.wait();
    ++done;
}

// Simple service for basic tests
struct simple_service : execution_context::service
{
    int value = 0;

    explicit simple_service(execution_context&)
    {
    }

    simple_service(execution_context&, int v)
        : value(v)
    {
    }

    void shutdown() override {}
};

// Service that tracks shutdown
struct tracking_service : execution_context::service
{
    bool& shutdown_called;

    explicit tracking_service(execution_context&, bool& flag)
        : shutdown_called(flag)
    {
    }

    void shutdown() override
    {
        shutdown_called = true;
    }
};

// Base service type for key_type tests
struct base_service : execution_context::service
{
    virtual int get_value() const = 0;
};

// Derived service with key_type
struct derived_service : base_service
{
    using key_type = base_service;

    int value;

    explicit derived_service(execution_context&)
        : value(42)
    {
    }

    derived_service(execution_context&, int v)
        : value(v)
    {
    }

    int get_value() const override { return value; }
    void shutdown() override {}
};

// Another derived service with same key_type
struct other_derived_service : base_service
{
    using key_type = base_service;

    explicit other_derived_service(execution_context&)
    {
    }

    int get_value() const override { return 99; }
    void shutdown() override {}
};

// Service with multiple constructor args
struct multi_arg_service : execution_context::service
{
    int a;
    std::string b;
    double c;

    multi_arg_service(execution_context&, int a_, std::string b_, double c_)
        : a(a_), b(std::move(b_)), c(c_)
    {
    }

    void shutdown() override {}
};

// Service that creates another service in constructor
struct nested_service : execution_context::service
{
    explicit nested_service(execution_context& ctx)
    {
        // This should work - nested service creation
        ctx.use_service<simple_service>();
    }

    void shutdown() override {}
};

// Reentrant registration: keyed_a's constructor creates keyed_b, which
// shares keyed_a's key_type. The key is registered while keyed_a's
// create() is still in flight, so the post-create re-check on the key
// type detects the conflict and rolls back. keyed_a and keyed_b both
// derive from shared_key_base (not from each other), so there is no
// construction recursion.
struct shared_key_base : execution_context::service
{
    void shutdown() override {}
};

struct keyed_b : shared_key_base
{
    using key_type = shared_key_base;
    explicit keyed_b(execution_context&) {}
};

struct keyed_a : shared_key_base
{
    using key_type = shared_key_base;
    explicit keyed_a(execution_context& ctx)
    {
        ctx.make_service<keyed_b>();
    }
};

// use_service() takes no constructor arguments, so racing instances
// reach the test through statics.
struct race_probe_base : execution_context::service
{
    static inline std::latch* gate = nullptr;
    static inline std::atomic<int> constructed{0};
    static inline std::atomic<int> destroyed_unshut{0};

    bool shut_ = false;

    race_probe_base()
    {
        constructed.fetch_add(1, std::memory_order_relaxed);
        // Hold both racers inside the constructor so one must lose
        gate->arrive_and_wait();
    }

    ~race_probe_base() override
    {
        if(! shut_)
            destroyed_unshut.fetch_add(1, std::memory_order_relaxed);
    }

    void shutdown() override
    {
        shut_ = true;
    }
};

template<int Tag>
struct race_probe : race_probe_base
{
    using key_type = race_probe_base;
    explicit race_probe(execution_context&) {}
};

} // namespace

struct execution_context_test
{
    void
    testConstruct()
    {
        // Basic construction and destruction
        {
            test_io_context ctx;
        }
    }

    void
    testHasService()
    {
        test_io_context ctx;

        // Initially no services
        BOOST_TEST(!ctx.has_service<simple_service>());

        // After adding, has_service returns true
        ctx.use_service<simple_service>();
        BOOST_TEST(ctx.has_service<simple_service>());
    }

    void
    testFindService()
    {
        test_io_context ctx;

        // Initially returns nullptr
        BOOST_TEST_EQ(ctx.find_service<simple_service>(), nullptr);

        // After adding, returns pointer
        ctx.use_service<simple_service>();
        BOOST_TEST_NE(ctx.find_service<simple_service>(), nullptr);
    }

    void
    testUseService()
    {
        test_io_context ctx;

        // Creates service if not present
        auto& svc1 = ctx.use_service<simple_service>();
        BOOST_TEST(ctx.has_service<simple_service>());

        // Returns same instance on subsequent calls
        auto& svc2 = ctx.use_service<simple_service>();
        BOOST_TEST_EQ(&svc1, &svc2);
    }

    void
    testMakeService()
    {
        test_io_context ctx;

        // Creates service with value
        auto& svc = ctx.make_service<simple_service>(42);
        BOOST_TEST_EQ(svc.value, 42);

        // Throws if service already exists
        BOOST_TEST_THROWS(
            ctx.make_service<simple_service>(100),
            std::invalid_argument);

        // Original value unchanged
        BOOST_TEST_EQ(ctx.find_service<simple_service>()->value, 42);
    }

    void
    testMakeServiceMultipleArgs()
    {
        test_io_context ctx;

        auto& svc = ctx.make_service<multi_arg_service>(
            123, std::string("hello"), 3.14);

        BOOST_TEST_EQ(svc.a, 123);
        BOOST_TEST_EQ(svc.b, "hello");
        BOOST_TEST_EQ(svc.c, 3.14);
    }

    void
    testKeyType()
    {
        test_io_context ctx;

        // Create derived service
        auto& svc = ctx.make_service<derived_service>(100);
        BOOST_TEST_EQ(svc.value, 100);

        // Can find via derived type
        BOOST_TEST(ctx.has_service<derived_service>());
        BOOST_TEST_NE(ctx.find_service<derived_service>(), nullptr);

        // Can find via base type (key_type)
        BOOST_TEST(ctx.has_service<base_service>());
        auto* base = ctx.find_service<base_service>();
        BOOST_TEST_NE(base, nullptr);
        BOOST_TEST_EQ(base->get_value(), 100);

        // Cannot add another service with same key_type
        BOOST_TEST_THROWS(
            ctx.make_service<other_derived_service>(),
            std::invalid_argument);
    }

    void
    testKeyTypeUseService()
    {
        test_io_context ctx;

        // use_service creates via derived type
        auto& svc = ctx.use_service<derived_service>();
        BOOST_TEST_EQ(svc.get_value(), 42);

        // Can lookup via base type
        BOOST_TEST(ctx.has_service<base_service>());
    }

    void
    testShutdown()
    {
        bool shutdown_called = false;

        {
            test_io_context ctx;
            ctx.make_service<tracking_service>(shutdown_called);
            BOOST_TEST(!shutdown_called);
        }

        // Shutdown called when context destroyed
        BOOST_TEST(shutdown_called);
    }

    // A service created after its context shut down starts shut down,
    // so it never holds work that its context can no longer run.
    void
    testServiceAfterShutdownStartsShutDown()
    {
        static int shutdowns;
        shutdowns = 0;
        struct counted_service : execution_context::service
        {
            explicit counted_service(execution_context&) {}
            void shutdown() override { ++shutdowns; }
        };
        bool made_shut_down = false;
        {
            closable_test_context ctx;
            ctx.shutdown();
            ctx.make_service<tracking_service>(made_shut_down);
            BOOST_TEST(made_shut_down);
            ctx.use_service<counted_service>();
            BOOST_TEST_EQ(shutdowns, 1);
        }
        // Not shut down a second time when the context is destroyed.
        BOOST_TEST_EQ(shutdowns, 1);
    }

    // A service's destructor still finds the older services, which are
    // destroyed after it.
    void
    testLiveServiceVisibleDuringDestroy()
    {
        static execution_context::service* seen;
        seen = nullptr;
        struct registry_service : execution_context::service
        {
            explicit registry_service(execution_context&) {}
            void shutdown() override {}
        };
        struct client_service : execution_context::service
        {
            execution_context* ctx;
            explicit client_service(execution_context& c) : ctx(&c)
            {
                ctx->use_service<registry_service>();
            }
            ~client_service()
            {
                seen = ctx->find_service<registry_service>();
            }
            void shutdown() override {}
        };
        {
            test_io_context ctx;
            ctx.use_service<client_service>();
        }
        BOOST_TEST(seen != nullptr);
    }

    // A service created while the context destroys its services is
    // destroyed too, not leaked.
    void
    testServiceCreatedDuringDestroy()
    {
        static int late_down;
        late_down = 0;
        struct late_service : execution_context::service
        {
            explicit late_service(execution_context&) {}
            ~late_service() { ++late_down; }
            void shutdown() override {}
        };
        struct older_service : execution_context::service
        {
            execution_context* ctx;
            explicit older_service(execution_context& c) : ctx(&c) {}
            ~older_service() { ctx->use_service<late_service>(); }
            void shutdown() override {}
        };
        {
            test_io_context ctx;
            ctx.make_service<older_service>();
        }
        BOOST_TEST_EQ(late_down, 1);
    }

    void
    testMultipleServices()
    {
        test_io_context ctx;

        ctx.make_service<simple_service>(1);
        ctx.make_service<multi_arg_service>(2, "test", 2.0);

        BOOST_TEST(ctx.has_service<simple_service>());
        BOOST_TEST(ctx.has_service<multi_arg_service>());

        BOOST_TEST_EQ(ctx.find_service<simple_service>()->value, 1);
        BOOST_TEST_EQ(ctx.find_service<multi_arg_service>()->a, 2);
    }

    void
    testNestedServiceCreation()
    {
        test_io_context ctx;

        // nested_service creates simple_service in its constructor
        ctx.use_service<nested_service>();

        // Both services should exist
        BOOST_TEST(ctx.has_service<nested_service>());
        BOOST_TEST(ctx.has_service<simple_service>());
    }

    void
    testReentrantKeyConflict()
    {
        test_io_context ctx;

        // keyed_a's constructor registers keyed_b under the shared key
        // before keyed_a finishes creating; the post-create re-check on
        // the key type then rolls keyed_a back.
        BOOST_TEST_THROWS(
            ctx.make_service<keyed_a>(),
            std::invalid_argument);

        // keyed_b was registered before the conflict was detected.
        BOOST_TEST(ctx.has_service<keyed_b>());
        BOOST_TEST(! ctx.has_service<keyed_a>());
    }

    void
    testConcurrentAccess()
    {
        test_io_context ctx;
        std::atomic<int> success_count{0};
        constexpr int num_threads = 8;

        std::vector<std::thread> threads;
        threads.reserve(num_threads);

        for(int i = 0; i < num_threads; ++i)
        {
            threads.emplace_back([&ctx, &success_count]{
                // All threads try to use_service simultaneously
                auto& svc = ctx.use_service<simple_service>();
                (void)svc;
                ++success_count;
            });
        }

        for(auto& t : threads)
            t.join();

        // All threads should succeed
        BOOST_TEST_EQ(success_count.load(), num_threads);

        // Only one service instance should exist
        BOOST_TEST(ctx.has_service<simple_service>());
    }

    void
    testTarget()
    {
        test_io_context ctx;

        // Matching type returns non-null
        auto* p = ctx.target<test_io_context>();
        BOOST_TEST_NE(p, nullptr);
        BOOST_TEST_EQ(p, &ctx);

        // Const overload
        execution_context const& cctx = ctx;
        auto* cp = cctx.target<test_io_context>();
        BOOST_TEST_NE(cp, nullptr);
        BOOST_TEST_EQ(cp, &ctx);

        // Wrong type returns nullptr
        struct other_context : execution_context {};
        BOOST_TEST_EQ(
            ctx.target<other_context>(),
            nullptr);

        // Wrong type through the const overload returns nullptr
        BOOST_TEST_EQ(
            cctx.target<other_context>(),
            nullptr);
    }

    void
    testGetFrameAllocator()
    {
        test_io_context ctx;

        // Default returns non-null (recycling allocator)
        auto* mr = ctx.get_frame_allocator();
        BOOST_TEST_NE(mr, nullptr);

        // Should be the recycling allocator
        BOOST_TEST_EQ(mr, get_recycling_memory_resource());
    }

    void
    testSetFrameAllocatorRawPointer()
    {
        test_io_context ctx;

        // Create a custom memory resource
        std::pmr::monotonic_buffer_resource custom;

        // Set it
        ctx.set_frame_allocator(&custom);

        // Get returns our custom resource
        BOOST_TEST_EQ(ctx.get_frame_allocator(), &custom);
    }

    void
    testSetFrameAllocatorTemplate()
    {
        test_io_context ctx;

        // Get default allocator for comparison
        auto* default_mr = ctx.get_frame_allocator();

        // Set using std::allocator
        ctx.set_frame_allocator(std::allocator<int>{});

        // Get returns non-null
        auto* new_mr = ctx.get_frame_allocator();
        BOOST_TEST_NE(new_mr, nullptr);

        // Should be different from default
        BOOST_TEST_NE(new_mr, default_mr);
    }

#if !defined(_WIN32) && !defined(NDEBUG)
    // Once a context has destroyed its services, a service created
    // later would outlive the derived context's members, so a debug
    // build stops the program.
    void
    testServiceCreatedAfterDestroyAsserts()
    {
        struct late_creating_context : execution_context
        {
            ~late_creating_context()
            {
                shutdown();
                destroy();
                make_service<simple_service>();
            }
        };
        BOOST_TEST(aborts([] {
            late_creating_context ctx;
        }));
    }
#endif

    void
    testShutdownRacesUseService()
    {
        struct late_service : execution_context::service
        {
            std::atomic<int>* count_;
            explicit late_service(execution_context&, std::atomic<int>* c)
                : count_(c) {}
            void shutdown() override
            {
                count_->fetch_add(1, std::memory_order_relaxed);
            }
        };

        struct local_ctx : execution_context
        {
            using execution_context::shutdown;
        };

        for(int i = 0; i < 200; ++i)
        {
            std::atomic<int> shutdown_count{0};
            std::atomic<bool> ready{false};
            std::atomic<bool> go{false};

            local_ctx ctx;
            std::thread t([&] {
                ready.store(true, std::memory_order_release);
                while(!go.load(std::memory_order_acquire))
                    std::this_thread::yield();
                ctx.make_service<late_service>(&shutdown_count);
            });
            while(!ready.load(std::memory_order_acquire))
                std::this_thread::yield();
            go.store(true, std::memory_order_release);
            ctx.shutdown();
            t.join();
            BOOST_TEST_EQ(shutdown_count.load(), 1);
        }
    }

    void
    testSetFrameAllocatorNullptr()
    {
        test_io_context ctx;
        ctx.set_frame_allocator(nullptr);
        BOOST_TEST_EQ(ctx.get_frame_allocator(), nullptr);
    }

    void
    testUseServiceKeyTypeConflict()
    {
        test_io_context ctx;
        auto& a = ctx.make_service<use_service_key_derived_a>();
        BOOST_TEST_THROWS(
            ctx.use_service<use_service_key_derived_b>(),
            std::invalid_argument);
        BOOST_TEST(ctx.find_service<use_service_key_base>() == &a);
    }

    void
    testDuplicateRegistrationDestructorQueriesContext()
    {
        struct racing_service : execution_context::service
        {
            execution_context& ctx_;
            explicit racing_service(execution_context& ctx, std::latch& gate)
                : ctx_(ctx)
            {
                gate.arrive_and_wait();
            }
            ~racing_service() override
            {
                std::ignore = ctx_.find_service<simple_service>();
            }
            void shutdown() override {}
        };

        test_io_context ctx;
        std::latch gate(2);
        std::atomic<int> threw{0};
        auto worker = [&] {
            try
            {
                ctx.make_service<racing_service>(gate);
            }
            catch(std::invalid_argument const&)
            {
                threw.fetch_add(1, std::memory_order_relaxed);
            }
        };
        std::thread t1(worker);
        std::thread t2(worker);
        t1.join();
        t2.join();
        BOOST_TEST_EQ(threw.load(), 1);
    }

    template<class F0, class F1>
    void
    checkLosingRacerShutDown(F0 f0, F1 f1)
    {
        for(int i = 0; i < 50; ++i)
        {
            race_probe_base::constructed = 0;
            race_probe_base::destroyed_unshut = 0;
            std::latch gate(2);
            race_probe_base::gate = &gate;
            {
                test_io_context ctx;
                std::thread t0([&] { f0(ctx); });
                std::thread t1([&] { f1(ctx); });
                t0.join();
                t1.join();
                BOOST_TEST(ctx.has_service<race_probe_base>());
            }
            BOOST_TEST_EQ(race_probe_base::constructed.load(), 2);
            BOOST_TEST_EQ(race_probe_base::destroyed_unshut.load(), 0);
        }
        race_probe_base::gate = nullptr;
    }

    template<class T>
    static void
    raceUse(execution_context& ctx, std::atomic<int>& threw)
    {
        try
        {
            std::ignore = ctx.use_service<T>();
        }
        catch(std::invalid_argument const&)
        {
            threw.fetch_add(1, std::memory_order_relaxed);
        }
    }

    template<class T>
    static void
    raceMake(execution_context& ctx, std::atomic<int>& threw)
    {
        try
        {
            std::ignore = ctx.make_service<T>();
        }
        catch(std::invalid_argument const&)
        {
            threw.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void
    testLosingRacerShutDown()
    {
        using same = race_probe<0>;
        std::atomic<int> threw{0};

        auto use_same = [&](execution_context& ctx) {
            raceUse<same>(ctx, threw);
        };
        checkLosingRacerShutDown(use_same, use_same);
        BOOST_TEST_EQ(threw.load(), 0);

        auto make_same = [&](execution_context& ctx) {
            raceMake<same>(ctx, threw);
        };
        checkLosingRacerShutDown(make_same, make_same);
        BOOST_TEST_EQ(threw.load(), 50);

        // Distinct types sharing a key_type: the loser fails on the key
        threw = 0;
        checkLosingRacerShutDown(
            [&](execution_context& ctx) {
                raceUse<race_probe<1>>(ctx, threw);
            },
            [&](execution_context& ctx) {
                raceUse<race_probe<2>>(ctx, threw);
            });
        BOOST_TEST_EQ(threw.load(), 50);

        threw = 0;
        checkLosingRacerShutDown(
            [&](execution_context& ctx) {
                raceMake<race_probe<1>>(ctx, threw);
            },
            [&](execution_context& ctx) {
                raceMake<race_probe<2>>(ctx, threw);
            });
        BOOST_TEST_EQ(threw.load(), 50);
    }

    void
    testReplacedAllocatorOutlivesParkedTask()
    {
        // Declared first: the context keeps the allocator until it dies
        alloc_counts counts;
        test_io_context ctx;
        ctx.set_frame_allocator(counting_allocator<std::byte>(counts));

        async_event ev;
        int done = 0;
        run_async(ctx.get_executor())(wait_then_count(ev, done));
        BOOST_TEST_EQ(done, 0);
        BOOST_TEST_GT(counts.allocs.load(), 0);

        ctx.set_frame_allocator(get_recycling_memory_resource());
        ev.set();

        BOOST_TEST_EQ(done, 1);
        BOOST_TEST(counts.balanced());
    }

    void
    testReplacedAllocatorPointerStaysValid()
    {
        // Declared first: the context keeps the allocator until it dies
        alloc_counts counts;
        test_io_context ctx;
        ctx.set_frame_allocator(counting_allocator<std::byte>(counts));
        auto* mr = ctx.get_frame_allocator();

        ctx.set_frame_allocator(std::allocator<std::byte>{});
        BOOST_TEST_NE(ctx.get_frame_allocator(), mr);

        void* p = mr->allocate(64);
        mr->deallocate(p, 64);
        BOOST_TEST_EQ(counts.allocs.load(), 1);
        BOOST_TEST(counts.balanced());
    }

    void
    testReplaceAllocatorRepeatedly()
    {
        constexpr int n = 4;
        alloc_counts counts[n];
        async_event ev;
        int done = 0;
        {
            test_io_context ctx;
            std::pmr::memory_resource* mrs[n];
            for(int i = 0; i < n; ++i)
            {
                ctx.set_frame_allocator(
                    counting_allocator<std::byte>(counts[i]));
                mrs[i] = ctx.get_frame_allocator();
                run_async(ctx.get_executor())(wait_then_count(ev, done));
                ctx.set_frame_allocator(get_recycling_memory_resource());
            }
            BOOST_TEST_EQ(done, 0);

            ev.set();
            BOOST_TEST_EQ(done, n);
            for(int i = 0; i < n; ++i)
            {
                BOOST_TEST_GT(counts[i].allocs.load(), 0);
                BOOST_TEST(counts[i].balanced());

                void* p = mrs[i]->allocate(32);
                mrs[i]->deallocate(p, 32);
            }
        }
        // Destroying the context releases every replaced adapter.
        for(int i = 0; i < n; ++i)
        {
            BOOST_TEST(counts[i].balanced());
            BOOST_TEST_EQ(counts[i].live.load(), 0);
        }
    }

    void
    run()
    {
        testLosingRacerShutDown();
        testDuplicateRegistrationDestructorQueriesContext();
        testUseServiceKeyTypeConflict();
        testSetFrameAllocatorNullptr();
        testShutdownRacesUseService();
        testServiceAfterShutdownStartsShutDown();
        testServiceCreatedDuringDestroy();
        testLiveServiceVisibleDuringDestroy();
        testConstruct();
        testHasService();
        testFindService();
        testUseService();
        testMakeService();
        testMakeServiceMultipleArgs();
        testKeyType();
        testKeyTypeUseService();
        testShutdown();
        testMultipleServices();
        testNestedServiceCreation();
        testReentrantKeyConflict();
        testConcurrentAccess();
        testTarget();
        testGetFrameAllocator();
        testSetFrameAllocatorRawPointer();
        testSetFrameAllocatorTemplate();
        testReplacedAllocatorOutlivesParkedTask();
        testReplacedAllocatorPointerStaysValid();
        testReplaceAllocatorRepeatedly();
#if !defined(_WIN32) && !defined(NDEBUG)
        testServiceCreatedAfterDestroyAsserts();
#endif
    }
};

TEST_SUITE(
    execution_context_test,
    "boost.capy.execution_context");

} // capy
} // boost
