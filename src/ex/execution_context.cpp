//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/recycling_memory_resource.hpp>
#include <boost/capy/detail/except.hpp>

namespace boost {
namespace capy {

execution_context::
execution_context()
    : frame_alloc_(get_recycling_memory_resource())
{
}

execution_context::
~execution_context()
{
    // A service created after a derived destructor destroyed the
    // services would be destroyed here, after the derived members it
    // may still reach.
    BOOST_CAPY_ASSERT(!destroyed_ || !head_);
    shutdown();
    destroy();

    // Last, since destroying queued work and services frees frames.
    while(owned_resource* p = owned_)
    {
        owned_ = p->prev;
        delete p;
    }
}

void
execution_context::
shutdown() noexcept
{
    service* p = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if(shutdown_.exchange(true, std::memory_order_acq_rel))
            return;
        p = head_;
    }

    while(p)
    {
        p->shutdown();
        p = p->next_;
    }
}

void
execution_context::
destroy() noexcept
{
    // One at a time, so a destructor can still find the services not
    // yet destroyed, and one it creates is destroyed in turn.
    while(service* p = head_)
    {
        head_ = p->next_;
        delete p;
    }
    destroyed_ = true;
}

execution_context::service*
execution_context::
find_impl(detail::type_index ti) const noexcept
{
    auto p = head_;
    while(p)
    {
        if(p->t0_ == ti || p->t1_ == ti)
            break;
        p = p->next_;
    }
    return p;
}

execution_context::service&
execution_context::
use_service_impl(factory& f)
{
    std::unique_lock<std::mutex> lock(mutex_);

    if(auto* p = find_impl(f.t0))
        return *p;
    if(f.t0 != f.t1 && find_impl(f.t1))
        detail::throw_invalid_argument();

    lock.unlock();

    // Create the service outside lock, enabling nested calls
    service* sp = f.create(*this);
    sp->t0_ = f.t0;
    sp->t1_ = f.t1;

    lock.lock();

    if(auto* p = find_impl(f.t0))
    {
        // The loser may already run work its constructor started, which
        // the service contract stops in shutdown(), not the destructor.
        lock.unlock();
        sp->shutdown();
        delete sp;
        return *p;
    }
    if(f.t0 != f.t1 && find_impl(f.t1))
    {
        lock.unlock();
        sp->shutdown();
        delete sp;
        detail::throw_invalid_argument();
    }

    sp->next_ = head_;
    head_ = sp;

    if(shutdown_.load(std::memory_order_acquire))
    {
        // Created after the context shut down: it starts shut down,
        // like the services that already were.
        lock.unlock();
        sp->shutdown();
    }
    return *sp;
}

execution_context::service&
execution_context::
make_service_impl(factory& f)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if(find_impl(f.t0))
            detail::throw_invalid_argument();
        if(f.t0 != f.t1 && find_impl(f.t1))
            detail::throw_invalid_argument();
    }

    // Unlocked to allow nested service creation from constructor
    service* p = f.create(*this);

    std::unique_lock<std::mutex> lock(mutex_);
    if(find_impl(f.t0))
    {
        lock.unlock();
        p->shutdown();
        delete p;
        detail::throw_invalid_argument();
    }

    p->t0_ = f.t0;
    if(f.t0 != f.t1)
    {
        if(find_impl(f.t1))
        {
            lock.unlock();
            p->shutdown();
            delete p;
            detail::throw_invalid_argument();
        }
        p->t1_ = f.t1;
    }
    else
    {
        p->t1_ = f.t0;
    }

    p->next_ = head_;
    head_ = p;

    if(shutdown_.load(std::memory_order_acquire))
    {
        // Created after the context shut down: it starts shut down,
        // like the services that already were.
        lock.unlock();
        p->shutdown();
    }
    return *p;
}

} // namespace capy
} // namespace boost
