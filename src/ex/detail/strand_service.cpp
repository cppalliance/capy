//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#include "src/ex/detail/strand_impl.hpp"
#include <boost/capy/ex/detail/strand_service.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/detail/config.hpp>
#include <coroutine>
#include <memory>
#include <tuple>
#include <utility>

namespace boost {
namespace capy {
namespace detail {

struct strand_service_state
{
    static constexpr std::size_t num_mutexes = 193;

    std::mutex mutex_;
    std::size_t salt_ = 0;
    std::unique_ptr<std::mutex> mutexes_[num_mutexes];
    intrusive_list<strand_impl> impl_list_;
    bool shutdown_ = false;
};

/** Concrete strand_service.

    Holds a shared mutex pool (193 entries) and a linked list of live
    impls (for shutdown traversal).
*/
class strand_service_impl : public strand_service
{
public:
    std::shared_ptr<strand_service_state> state_ =
        std::make_shared<strand_service_state>();

    explicit
    strand_service_impl(execution_context&)
    {
    }

    std::shared_ptr<strand_impl>
    create_implementation() override
    {
        auto new_impl = std::make_shared<strand_impl>();

        std::lock_guard<std::mutex> lock(state_->mutex_);
        if(state_->shutdown_)
        {
            // Born closed, like the strands shutdown() closed: it
            // borrows nothing from this service.
            new_impl->locked_ = true;
            return new_impl;
        }

        std::size_t s = state_->salt_++;
        std::size_t idx = reinterpret_cast<std::size_t>(new_impl.get());
        idx += idx >> 3;
        idx ^= s + 0x9e3779b9 + (idx << 6) + (idx >> 2);
        idx %= strand_service_state::num_mutexes;
        if(!state_->mutexes_[idx])
            state_->mutexes_[idx] = std::make_unique<std::mutex>();
        new_impl->mutex_ = state_->mutexes_[idx].get();
        new_impl->state_ = state_;

        state_->impl_list_.push_back(new_impl.get());
        new_impl->service_.store(this, std::memory_order_release);

        return new_impl;
    }

    // Returns true when the caller must post the strand invoker.
    static bool
    enqueue(strand_impl& impl, work_item&& w)
    {
        // A closed strand never locks: the mutex it borrowed may have
        // gone with its service.
        if(impl.service_.load(std::memory_order_acquire))
        {
            std::lock_guard<std::mutex> lock(*impl.mutex_);
            if(impl.service_.load(std::memory_order_relaxed))
            {
                impl.pending_.push(std::move(w));
                if(!impl.locked_)
                {
                    impl.locked_ = true;
                    return true;
                }
                return false;
            }
        }
        // Shut down: nothing will run it, so destroy/unwind it as its holder.
        w.reset();
        return false;
    }

    enum class withdrawal
    {
        alone,
        followed,
        taken
    };

    // Takes back a work item whose invoker could not be posted.
    // `taken` means a shutdown took it first and abandoned it.
    static withdrawal
    withdraw(strand_impl& impl, work_item& out) noexcept
    {
        std::lock_guard<std::mutex> lock(*impl.mutex_);
        if(!impl.service_.load(std::memory_order_relaxed))
            return withdrawal::taken;
        // Nothing takes from the queue while it waits for an invoker,
        // so the item is still first.
        out = impl.pending_.pop_front();
        BOOST_CAPY_ASSERT(static_cast<bool>(out));
        // Posts queued behind `out` returned trusting its invoker, so
        // the strand stays locked until one runs them.
        if(!impl.pending_.empty())
            return withdrawal::followed;
        impl.locked_ = false;
        return withdrawal::alone;
    }

    // Gives up queued work that no invoker can be posted to run.
    static void
    abandon_pending(strand_impl& impl) noexcept
    {
        strand_queue::taken_batch batch;
        {
            std::lock_guard<std::mutex> lock(*impl.mutex_);
            if(!impl.service_.load(std::memory_order_relaxed))
                return;
            batch = impl.pending_.take_all();
            impl.locked_ = false;
        }
        strand_queue::abandon_batch(batch);
    }

    static void
    dispatch_pending(strand_impl& impl)
    {
        strand_queue::taken_batch batch;
        {
            std::lock_guard<std::mutex> lock(*impl.mutex_);
            batch = impl.pending_.take_all();
        }
        impl.pending_.dispatch_batch(batch);
    }

    static bool
    try_unlock(strand_impl& impl)
    {
        std::lock_guard<std::mutex> lock(*impl.mutex_);
        if(impl.pending_.empty())
        {
            impl.dispatch_thread_.store(
                std::thread::id{}, std::memory_order_relaxed);
            impl.locked_ = false;
            return true;
        }
        return false;
    }

    static void
    set_dispatch_thread(strand_impl& impl) noexcept
    {
        impl.dispatch_thread_.store(
            std::this_thread::get_id(), std::memory_order_relaxed);
    }

    static void BOOST_CAPY_CORO_ABI
    do_invoker_resume(frame_cb* p)
    {
        auto* node = static_cast<strand_impl::invoker_node*>(p);
        auto keepalive = std::move(node->keepalive);
        auto* impl = keepalive.get();
        for(;;)
        {
            set_dispatch_thread(*impl);
            dispatch_pending(*impl);
            if(try_unlock(*impl))
                return;
        }
    }

    static void BOOST_CAPY_CORO_ABI
    do_invoker_destroy(frame_cb* p) noexcept
    {
        auto* node = static_cast<strand_impl::invoker_node*>(p);
        auto keepalive = std::move(node->keepalive);
        (void)keepalive;
    }

    static void
    post_invoker(
        std::shared_ptr<strand_impl> const& impl,
        executor_ref ex)
    {
        auto& node = impl->invoker_;
        node.resume = &do_invoker_resume;
        node.destroy = &do_invoker_destroy;
        node.next = nullptr;
        node.keepalive = impl;
        work_item w{&node};
        try
        {
            ex.post(std::move(w));
        }
        catch(...)
        {
            std::ignore = w.release();
            node.keepalive.reset();
            throw;
        }
    }

protected:
    void
    shutdown() override
    {
        strand_queue::taken_batch doomed;
        {
            std::lock_guard<std::mutex> lock(state_->mutex_);
            state_->shutdown_ = true;
            while(auto* p = state_->impl_list_.pop_front())
            {
                std::lock_guard<std::mutex> impl_lock(*p->mutex_);
                p->locked_ = true;
                doomed.splice(p->pending_.take_all());
                p->service_.store(nullptr, std::memory_order_release);
            }
        }
        // Outside the mutexes: a destroyed frame may drop the last
        // strand handle and re-enter the service.
        strand_queue::abandon_batch(doomed);
    }
};

// A post that throws leaves the caller holding `caller_w`, unless a
// shutdown already took and abandoned it.
static
void
post_or_withdraw(
    std::shared_ptr<strand_impl> const& impl,
    executor_ref ex,
    work_item& caller_w)
{
    try
    {
        strand_service_impl::post_invoker(impl, ex);
    }
    catch(...)
    {
        using withdrawal = strand_service_impl::withdrawal;
        auto const w = strand_service_impl::withdraw(*impl, caller_w);
        if(w == withdrawal::taken)
            return;
        if(w == withdrawal::followed)
        {
            try
            {
                strand_service_impl::post_invoker(impl, ex);
            }
            catch(...)
            {
                strand_service_impl::abandon_pending(*impl);
            }
        }
        throw;
    }
}

strand_impl::~strand_impl()
{
    strand_queue::taken_batch batch;
    if(state_)
    {
        std::lock_guard<std::mutex> lock(state_->mutex_);
        if(service_.load(std::memory_order_relaxed))
        {
            state_->impl_list_.remove(this);
            service_.store(nullptr, std::memory_order_relaxed);
        }
        batch = pending_.take_all();
    }
    else
    {
        batch = pending_.take_all();
    }
    // Nothing can run these any more: give them up.
    strand_queue::abandon_batch(batch);
}

strand_service::
strand_service()
    : service()
{
}

strand_service::
~strand_service() = default;

bool
strand_service::
running_in_this_thread(strand_impl& impl) noexcept
{
    return impl.dispatch_thread_.load(
        std::memory_order_relaxed) == std::this_thread::get_id();
}

std::coroutine_handle<>
strand_service::
dispatch(
    std::shared_ptr<strand_impl> const& impl,
    executor_ref ex,
    coro_chain&& c)
{
    if(running_in_this_thread(*impl))
        return c.release_handle();

    if(strand_service_impl::enqueue(*impl, std::move(c)))
        post_or_withdraw(impl, ex, c);
    return std::noop_coroutine();
}

void
strand_service::
post(
    std::shared_ptr<strand_impl> const& impl,
    executor_ref ex,
    work_item&& w)
{
    if(strand_service_impl::enqueue(*impl, std::move(w)))
        post_or_withdraw(impl, ex, w);
}

strand_service&
get_strand_service(execution_context& ctx)
{
    return ctx.use_service<strand_service_impl>();
}

} // namespace detail
} // namespace capy
} // namespace boost
