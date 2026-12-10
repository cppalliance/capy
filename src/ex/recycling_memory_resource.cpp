//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#include <boost/capy/ex/recycling_memory_resource.hpp>

#include <new>
#include <tuple>

namespace boost {
namespace capy {

// Instance destruction does nothing: the resource is stateless (all pools
// are static). Global-pool cleanup is owned by global()'s holder, exactly
// as in the original where the global pool's own destructor drained it,
// independent of any instance lifetime.
recycling_memory_resource::~recycling_memory_resource() = default;

#if (defined(BOOST_CAPY_DYN_LINK) || defined(BOOST_ALL_DYN_LINK)) && \
    !defined(BOOST_CAPY_STATIC_LINK)

recycling_memory_resource::pool&
recycling_memory_resource::local() noexcept
{
    static thread_local pool p;
    return p;
}

#endif

bool
recycling_memory_resource::arm_thread_cleanup(pool& lp) noexcept
{
    struct janitor
    {
        ~janitor()
        {
            // Return this thread's cached blocks to the OS so nothing
            // leaks at thread exit. The pool has a trivial dtor, so its
            // thread-local storage is still valid here.
            auto& p = local();
            for(auto& b : p.buckets)
                while(b.count > 0)
                    detail::aligned_deallocate(b.pop(), detail::frame_alignment);
            p.cleanup_state = 2;
        }
    };
    if(lp.cleanup_state == 2)
        return false;
    if(lp.cleanup_state == 0)
    {
        static thread_local janitor j;
        std::ignore = j;
        lp.cleanup_state = 1;
    }
    return true;
}

namespace {

// Protected by global_mutex(). Set when global()'s holder drains at
// process exit so late slow-path calls bypass the destroyed pool.
bool global_drained = false;

} // namespace

recycling_memory_resource::pool&
recycling_memory_resource::global() noexcept
{
    // Holder gives the global pool a destructor (the trivial-dtor pool type
    // itself must stay guard-free for local()). Runs unconditionally at
    // process exit, mirroring the original global pool destructor, and is
    // locked because a worker thread may still be in a slow path. This path
    // is cold (slow paths only), so the holder's guard costs nothing hot.
    struct holder
    {
        pool p;

        ~holder()
        {
            std::lock_guard<std::mutex> lock(global_mutex());
            for(auto& b : p.buckets)
                while(b.count > 0)
                    detail::aligned_deallocate(b.pop(), detail::frame_alignment);
            global_drained = true;
        }
    };
    static holder h;
    return h.p;
}

std::mutex&
recycling_memory_resource::global_mutex() noexcept
{
    // Never destroyed: it is locked during process-exit teardown (in
    // global()'s holder destructor), after a function-local `static
    // std::mutex` could itself have been destroyed. Placement-new into
    // static storage owns no heap allocation, so there is nothing to leak.
    alignas(std::mutex) static unsigned char storage[sizeof(std::mutex)];
    static std::mutex* const mtx =
        ::new(static_cast<void*>(storage)) std::mutex();
    return *mtx;
}

void*
recycling_memory_resource::allocate_slow(
    std::size_t rounded, std::size_t idx)
{
    // Once this thread's pool was drained at exit, take one block and
    // leave the pool empty: nothing would release a refill.
    auto& lp = local();
    bool const cache = arm_thread_cleanup(lp);
    void* p = nullptr;
    std::size_t refilled = 0;
    {
        std::lock_guard<std::mutex> lock(global_mutex());
        if(!global_drained)
        {
            auto& b = global().buckets[idx];
            if(cache)
            {
                auto& lb = lp.buckets[idx];
                p = b.pop(lb);
                refilled = lb.count;
            }
            else
            {
                p = b.pop();
            }
        }
    }
    if(p == nullptr)
        return detail::aligned_allocate(rounded, detail::frame_alignment);

    // A thread that only allocates never frees into its pool, so its
    // refills are what drive its decay passes.
    lp.arrivals += refilled;
    if(lp.arrivals >= decay_period)
        decay(lp);
    return p;
}

void
recycling_memory_resource::deallocate_slow(
    pool& lp, void* p, std::size_t idx) noexcept
{
    // Arms thread-exit cleanup for any thread that caches via deallocate,
    // including consumer threads that never allocate; after that cleanup,
    // the block bypasses the local pool.
    if(lp.cleanup_state == 1 || arm_thread_cleanup(lp))
    {
        if(++lp.arrivals >= decay_period)
            decay(lp);
        if(lp.buckets[idx].push(p, bucket_capacity(idx)))
            return;
    }
    {
        std::lock_guard<std::mutex> lock(global_mutex());
        if(!global_drained &&
            global().buckets[idx].push(p, bucket_capacity(idx)))
            return;
    }
    detail::aligned_deallocate(p, detail::frame_alignment);
}

void
recycling_memory_resource::decay(pool& lp) noexcept
{
    lp.arrivals = 0;

    // Unlink each bucket's share before taking the lock, so the walk
    // through the blocks happens outside it.
    node* heads[num_classes] = {};
    node* tails[num_classes] = {};
    std::size_t counts[num_classes] = {};
    for(std::size_t i = 0; i < num_classes; ++i)
    {
        auto& b = lp.buckets[i];
        std::size_t const share = (b.low + 1) / 2;
        if(share > 0)
        {
            heads[i] = b.head;
            node* t = b.head;
            for(std::size_t k = 1; k < share; ++k)
                t = t->next;
            b.head = t->next;
            b.count -= share;
            tails[i] = t;
            counts[i] = share;
        }
        b.low = b.count;
    }

    node* spill = nullptr;
    {
        std::lock_guard<std::mutex> lock(global_mutex());
        if(global_drained)
        {
            for(std::size_t i = 0; i < num_classes; ++i)
            {
                if(counts[i] == 0)
                    continue;
                tails[i]->next = spill;
                spill = heads[i];
            }
        }
        else
        {
            auto& gp = global();
            for(std::size_t i = 0; i < num_classes; ++i)
            {
                if(counts[i] == 0)
                    continue;
                auto& g = gp.buckets[i];
                // A share that doesn't fit whole is released whole: topping
                // off a bucket already at least half full would mean walking
                // the chain under the lock.
                if(g.count + counts[i] <= bucket_capacity(i))
                {
                    tails[i]->next = g.head;
                    g.head = heads[i];
                    g.count += counts[i];
                }
                else
                {
                    tails[i]->next = spill;
                    spill = heads[i];
                }
            }
        }
    }
    while(spill != nullptr)
    {
        node* n = spill;
        spill = n->next;
        detail::aligned_deallocate(n, detail::frame_alignment);
    }
}

void*
recycling_memory_resource::allocate_oversized(
    std::size_t bytes, std::size_t alignment)
{
    return detail::aligned_allocate(
        bytes, detail::max_align(alignment, detail::frame_alignment));
}

void
recycling_memory_resource::deallocate_oversized(
    void* p, std::size_t, std::size_t alignment) noexcept
{
    detail::aligned_deallocate(
        p, detail::max_align(alignment, detail::frame_alignment));
}

void*
recycling_memory_resource::do_allocate(std::size_t bytes, std::size_t alignment)
{
    if(bytes > max_class_size ||
        alignment > detail::frame_alignment) BOOST_CAPY_UNLIKELY
        return allocate_oversized(bytes, alignment);
    return allocate_pooled(bytes);
}

void
recycling_memory_resource::do_deallocate(void* p, std::size_t bytes, std::size_t alignment)
{
    if(bytes > max_class_size ||
        alignment > detail::frame_alignment) BOOST_CAPY_UNLIKELY
    {
        deallocate_oversized(p, bytes, alignment);
        return;
    }
    deallocate_pooled(p, bytes);
}

std::pmr::memory_resource*
get_recycling_memory_resource() noexcept
{
    // Never destroyed: static destructors constructed before the first
    // call may still deallocate through this pointer at process exit.
    // Placement-new into static storage owns no heap allocation, so
    // there is nothing to leak.
    alignas(recycling_memory_resource)
        static unsigned char storage[sizeof(recycling_memory_resource)];
    static recycling_memory_resource* const instance =
        ::new(static_cast<void*>(storage)) recycling_memory_resource();
    return instance;
}

} // namespace capy
} // namespace boost
