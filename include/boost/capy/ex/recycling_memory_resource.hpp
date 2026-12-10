//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_RECYCLING_MEMORY_RESOURCE_HPP
#define BOOST_CAPY_RECYCLING_MEMORY_RESOURCE_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/detail/aligned_memory.hpp>

#if BOOST_CAPY_CXX_VERSION >= 202002L
# include <bit>
#endif
#include <cstddef>
#include <memory_resource>
#include <mutex>
#include <new>

namespace boost {
namespace capy {

/** Recycles freed blocks through per-thread pools, with a shared pool for cross-thread reuse.

    This memory resource recycles memory blocks using power-of-two
    size classes for O(1) allocation lookup. It maintains a thread-local
    pool for fast lock-free access and a global pool for cross-thread
    block sharing.

    Size classes: 64, 128, 256, 512, 1024, 2048 bytes.
    Allocations larger than 2048 bytes bypass the pools entirely.
    So do requests aligned stricter than both
    `__STDCPP_DEFAULT_NEW_ALIGNMENT__` and `alignof(std::max_align_t)`.

    Each pool caches at most 256 KiB of blocks per size class:
    4096 blocks of the smallest class, 128 of the largest. A freed
    block that fits in neither the thread's pool nor the global pool
    goes back to `::operator delete`.

    Blocks a thread caches but stops using drain back to the global
    pool. The drain runs as the thread goes on freeing blocks or
    refilling from the global pool. Other threads can then reuse what a
    burst leaves behind. Blocks the global pool has no room for go back
    to `::operator delete`.

    This is the default frame allocator of an @ref execution_context.
    @ref run_async uses the execution context's frame allocator when no
    allocator is given. Some execution contexts, such as
    @ref thread_pool, replace that default.

    @par Thread Safety
    Thread-safe. The thread-local pool requires no synchronization.
    The global pool uses a mutex for cross-thread access.

    @par Example
    @par !example example


    @see @ref get_recycling_memory_resource
    @see @ref run_async
*/
BOOST_CAPY_MSVC_WARNING_PUSH
BOOST_CAPY_MSVC_WARNING_DISABLE(4275) // non dll-interface base class
class BOOST_CAPY_DECL recycling_memory_resource : public std::pmr::memory_resource
{
    static constexpr std::size_t num_classes = 6;
    static constexpr std::size_t min_class_size = 64;   // 2^6
    static constexpr std::size_t max_class_size = 2048; // 2^11
#if BOOST_CAPY_CXX_VERSION >= 202002L
    static constexpr int min_class_shift = std::countr_zero(min_class_size);
#else
    static constexpr int min_class_shift = 6;
#endif
    static constexpr std::size_t max_cached_bytes = 256 * 1024;

    // Frees on one thread, plus blocks it refills from the global pool,
    // between decay passes. Allocations served from the thread's pool
    // aren't counted, which keeps the counter off that path.
    static constexpr std::size_t decay_period = 4096;

    static constexpr std::size_t
    class_index_for(std::size_t bytes) noexcept
    {
        if(bytes <= min_class_size)
            return 0;
#if BOOST_CAPY_CXX_VERSION >= 202002L
        return static_cast<std::size_t>(
            std::bit_width(bytes - 1) - min_class_shift);
#else
        std::size_t x = bytes - 1;
        int w = 0;
        while(x != 0)
        {
            x >>= 1;
            ++w;
        }
        return static_cast<std::size_t>(w - min_class_shift);
#endif
    }

    static constexpr std::size_t
    bucket_capacity(std::size_t idx) noexcept
    {
        return max_cached_bytes >> (idx + min_class_shift);
    }

    // Cached blocks are linked through their own storage, so a bucket
    // holds any number of them without a side array.
    struct node
    {
        node* next;
    };

    struct bucket
    {
        node* head = nullptr;
        std::size_t count = 0;

        // Fewest blocks cached since the last decay pass: that many sat
        // unused through the whole period.
        std::size_t low = 0;

        void* pop() noexcept
        {
            node* n = head;
            if(n == nullptr)
                return nullptr;
            head = n->next;
            --count;
            if(count < low)
                low = count;
            return n;
        }

        // Peter Dimov's idea
        // `b` must be empty: its chain is overwritten.
        void* pop(bucket& b) noexcept
        {
            if(head == nullptr)
                return nullptr;
            b.head = head;
            b.count = count;
            head = nullptr;
            count = 0;
            low = 0;
            return b.pop();
        }

        bool push(void* p, std::size_t capacity) noexcept
        {
            if(count >= capacity)
                return false;
            head = ::new(p) node{head};
            ++count;
            return true;
        }
    };

    struct pool
    {
        bucket buckets[num_classes];
        std::size_t arrivals = 0;
        // 0 = unarmed, 1 = armed, 2 = drained at thread exit.
        unsigned char cleanup_state = 0;

        // No destructor: a non-trivial dtor forces a guard variable on the
        // thread_local in local(), checked on every alloc/free. Constant
        // initialization plus a trivial dtor makes that access a bare TLS
        // load. Cached blocks are instead reclaimed explicitly: per-thread
        // by arm_thread_cleanup() at thread exit, and the global pool by
        // global()'s holder destructor at process exit.
    };

#if (defined(BOOST_CAPY_DYN_LINK) || defined(BOOST_ALL_DYN_LINK)) && \
    !defined(BOOST_CAPY_STATIC_LINK)
    // A shared build defines this thread's pool in the library: inline,
    // each module would cache in a pool of its own, which the library's
    // thread-exit cleanup never drains.
    static pool& local() noexcept;
#else
    static BOOST_CAPY_TLS_NOINLINE pool& local() noexcept
    {
        static thread_local pool p;
        return p;
    }
#endif

    static pool& global() noexcept;
    static std::mutex& global_mutex() noexcept;

    void* allocate_slow(std::size_t rounded, std::size_t idx);

    // Cold part of deallocate_pooled: arming, decay, full bucket, global.
    BOOST_CAPY_NOINLINE static void deallocate_slow(
        pool& lp, void* p, std::size_t idx) noexcept;

    // The caller has checked the alignment.
    BOOST_CAPY_FORCEINLINE void*
    allocate_pooled(std::size_t bytes)
    {
        if(bytes > max_class_size) BOOST_CAPY_UNLIKELY
            return allocate_oversized(bytes, detail::frame_alignment);
        std::size_t idx = class_index_for(bytes);
        if(auto* p = local().buckets[idx].pop())
            return p;
        return allocate_slow(min_class_size << idx, idx);
    }

    BOOST_CAPY_FORCEINLINE void
    deallocate_pooled(void* p, std::size_t bytes) noexcept
    {
        // Out of line: GCC 15 flags a global delete inlined into a
        // coroutine frame's destroy as mismatched with the frame's
        // class-specific operator new (-Wmismatched-new-delete).
        if(bytes > max_class_size) BOOST_CAPY_UNLIKELY
        {
            deallocate_oversized(p, bytes, detail::frame_alignment);
            return;
        }
        std::size_t idx = class_index_for(bytes);
        auto& lp = local();
        std::size_t const arrivals = lp.arrivals + 1;
        if(lp.cleanup_state == 1 &&
            arrivals < decay_period &&
            lp.buckets[idx].push(p, bucket_capacity(idx)))
        {
            lp.arrivals = arrivals;
            return;
        }
        deallocate_slow(lp, p, idx);
    }

    // Requests too large or too aligned for the pools.
    BOOST_CAPY_NOINLINE void*
    allocate_oversized(std::size_t bytes, std::size_t alignment);

    BOOST_CAPY_NOINLINE void
    deallocate_oversized(
        void* p, std::size_t bytes, std::size_t alignment) noexcept;

    // Move half of each bucket's idle blocks to the global pool, or
    // release them when it has no room. Halving, rather than emptying,
    // leaves a burst that skips one period half its blocks.
    static void decay(pool& lp) noexcept;

    // Register a thread-exit callback that drains this thread's local
    // pool back to the OS. Called only off the hot path: from
    // allocate_slow, and from deallocate_slow while cleanup_state != 1.
    // Returns false once that callback has run: nothing drains the local
    // pool after it, so frees must bypass it.
    static bool arm_thread_cleanup(pool& lp) noexcept;

public:
    /** Destroy the resource.

        No cached block is released here. Every pool is static, so an
        instance holds no state of its own. The thread-local pool is
        drained at thread exit, and the global pool at process exit.
    */
    ~recycling_memory_resource();

    /** Allocate without virtual dispatch.

        A request larger than the largest size class (2048 bytes), or
        aligned stricter than both `__STDCPP_DEFAULT_NEW_ALIGNMENT__` and
        `alignof(std::max_align_t)`, bypasses the pools and goes straight
        to `::operator new`.

        @par Complexity
        Amortized constant. Now and then a call also hands this thread's
        idle cached blocks to the global pool, or releases them when it
        has no room.

        A pooled block is rounded up to its size class, so it may be
        larger than requested.

        @throws std::bad_alloc If the underlying `::operator new` fails.

        @param bytes The number of bytes to allocate.

        @param alignment The requested alignment. It must be a power of
        two, as `std::pmr::memory_resource::allocate` requires.

        @return A pointer to a block of at least `bytes` bytes.
    */
    BOOST_CAPY_FORCEINLINE void*
    allocate_fast(std::size_t bytes, std::size_t alignment)
    {
        // Pooled blocks have the alignment frames request.
        if(alignment > detail::frame_alignment) BOOST_CAPY_UNLIKELY
            return allocate_oversized(bytes, alignment);
        return allocate_pooled(bytes);
    }

    /** Deallocate without virtual dispatch.

        The block is cached in the pool of the thread that frees it, not
        the thread that allocated it.

        @par Complexity
        Amortized constant. Now and then a call also hands this thread's
        idle cached blocks to the global pool, or releases them when it
        has no room.

        @param p The block to return. It must have come from
        @ref allocate_fast or @ref do_allocate on this resource.

        @param bytes The size the block was allocated with. The size class
        is recomputed from it, so passing a different value puts the block
        in the wrong bucket.

        @param alignment The alignment the block was allocated with. It
        decides how the block is freed, so passing a different value
        frees it the wrong way, which is undefined behavior.
    */
    BOOST_CAPY_FORCEINLINE void
    deallocate_fast(void* p, std::size_t bytes, std::size_t alignment)
    {
        if(alignment > detail::frame_alignment) BOOST_CAPY_UNLIKELY
        {
            deallocate_oversized(p, bytes, alignment);
            return;
        }
        deallocate_pooled(p, bytes);
    }

protected:
    /** Allocate through the `std::pmr::memory_resource` interface.

        Behaves as @ref allocate_fast, so it has that function's contract.
        Call `allocate_fast` directly to skip the virtual dispatch.

        @throws std::bad_alloc If the underlying `::operator new` fails.

        @param bytes The number of bytes to allocate.

        @param alignment The requested alignment.

        @return A pointer to a block of at least `bytes` bytes.
    */
    void*
    do_allocate(std::size_t bytes, std::size_t alignment) override;

    /** Deallocate through the `std::pmr::memory_resource` interface.

        Behaves as @ref deallocate_fast, so it has that function's
        contract.

        @param p The block to return, as obtained from this resource.

        @param bytes The size the block was allocated with.

        @param alignment The alignment the block was allocated with.
    */
    void
    do_deallocate(void* p, std::size_t bytes, std::size_t alignment) override;

    /** Compare this resource with another for equality.

        Equality is object identity: two distinct
        `recycling_memory_resource` objects compare unequal, even though the
        pools they draw from are static and therefore shared.

        @param other The resource to compare against.

        @return `true` if `other` is the same object as `*this`; otherwise
        `false`.
    */
    bool
    do_is_equal(const memory_resource& other) const noexcept override
    {
        return this == &other;
    }
};
BOOST_CAPY_MSVC_WARNING_POP

/** Return a pointer to the process-wide recycling memory resource.

    The returned pointer is valid for the lifetime of the program.
    This is the default frame allocator of an @ref execution_context.

    @return Pointer to the recycling memory resource.

    @see @ref recycling_memory_resource
    @see @ref run_async
*/
BOOST_CAPY_DECL
std::pmr::memory_resource*
get_recycling_memory_resource() noexcept;

} // namespace capy
} // namespace boost

#endif
