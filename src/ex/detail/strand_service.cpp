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
#include <boost/capy/detail/config.hpp>
#include <memory>
#include <mutex>
#include <tuple>
#include <utility>

#if BOOST_CAPY_STRAND_SRWLOCK
# ifndef NOMINMAX
#  define NOMINMAX
# endif
# ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
# endif
# include <windows.h>
#endif

/*
    Bounded-repost ownership and serialization protocol:

    do_invoker_resume runs at most max_items (256) items per activation
    so a busy strand yields its worker thread back to the inner executor.
    When pending_ remains non-empty after max_items:
    - locked_ stays true across the repost gap so concurrent strand::post
      and strand::dispatch calls append to pending_ without posting a
      second invoker_node.
    - scoped_active_strand exits before post_invoker(*impl) so
      tl_strand_top is cleared on the exiting worker before another
      worker can dequeue and resume the reposted invoker_node.
    - post_invoker increments refs_ before release_guard decrements the
      prior turn's reference, keeping strand_impl and its stored inner
      executor alive until the final invoker turn unlocks or ~strand_impl
      finishes abandoning queued items.
*/

namespace boost {
namespace capy {
namespace detail {

namespace {

struct strand_call_frame
{
    strand_impl const* impl;
    strand_call_frame* prev;
};

thread_local strand_call_frame* tl_strand_top = nullptr;

struct scoped_active_strand
{
    strand_call_frame frame;

    explicit scoped_active_strand(strand_impl const* impl) noexcept
        : frame{impl, tl_strand_top}
    {
        tl_strand_top = &frame;
    }

    ~scoped_active_strand() noexcept
    {
        tl_strand_top = frame.prev;
    }
};

} // namespace

struct strand_service_state
{
#if BOOST_CAPY_STRAND_SRWLOCK
    strand_srw_mutex mutex_;
#elif BOOST_CAPY_STRAND_SLIM_MUTEX
    strand_slim_mutex mutex_;
#else
    std::mutex mutex_;
#endif
    intrusive_list<strand_impl> impl_list_;
    bool shutdown_ = false;
};

#if BOOST_CAPY_STRAND_SRWLOCK
static_assert(sizeof(strand_srw_mutex) == sizeof(SRWLOCK));
static_assert(alignof(strand_srw_mutex) == alignof(SRWLOCK));

void
strand_srw_mutex::lock() noexcept
{
    AcquireSRWLockExclusive(reinterpret_cast<PSRWLOCK>(&ptr_));
}

void
strand_srw_mutex::unlock() noexcept
{
    ReleaseSRWLockExclusive(reinterpret_cast<PSRWLOCK>(&ptr_));
}
#endif

/** Concrete strand_service.

    Allocates one `strand_impl` per strand and tracks live impls
    in an intrusive list for shutdown traversal.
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

    strand_impl*
    create_implementation(
        void const* ex,
        strand_executor_ops const& ops) override
    {
        auto new_impl = std::make_unique<strand_impl>();
        ops.init(ex, new_impl->ex_sbo_, new_impl->ex_ptr_);
        new_impl->ex_ops_ = &ops;
        new_impl->invoker_.resume = &do_invoker_resume;
        new_impl->invoker_.destroy = &do_invoker_destroy;
        new_impl->invoker_.impl = new_impl.get();

        std::lock_guard lock(state_->mutex_);
        if(state_->shutdown_)
        {
            // Born closed, like the strands shutdown() closed.
            new_impl->locked_ = true;
            return new_impl.release();
        }

        new_impl->state_ = state_;

        state_->impl_list_.push_back(new_impl.get());
        new_impl->service_.store(this, std::memory_order_release);

        return new_impl.release();
    }

#if BOOST_CAPY_STRAND_SRWLOCK
    static strand_srw_mutex& impl_mutex(strand_impl& impl) noexcept
    {
        return impl.mutex_;
    }
#elif BOOST_CAPY_STRAND_SLIM_MUTEX
    static strand_slim_mutex& impl_mutex(strand_impl& impl) noexcept
    {
        return impl.mutex_;
    }
#else
    static std::mutex& impl_mutex(strand_impl& impl) noexcept
    {
        return impl.mutex_;
    }
#endif

    // Returns true when the caller must post the strand invoker.
    static bool
    enqueue(strand_impl& impl, work_item&& w)
    {
        // A closed strand never locks: if using the fallback pool,
        // the borrowed mutex may have gone with its service.
        if(impl.service_.load(std::memory_order_acquire))
        {
            std::lock_guard lock(impl_mutex(impl));
            if(impl.service_.load(std::memory_order_relaxed))
            {
                if(!impl.locked_)
                {
                    impl.locked_ = true;
                    impl.first_.store(w.release(), std::memory_order_release);
                    return true;
                }
                impl.pending_.push(std::move(w));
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
        std::lock_guard lock(impl_mutex(impl));
        if(!impl.service_.load(std::memory_order_relaxed))
            return withdrawal::taken;
        auto* f = impl.first_.exchange(nullptr, std::memory_order_acq_rel);
        BOOST_CAPY_ASSERT(f != nullptr);
        out = work_item{f};
        // Posts queued behind `out` returned trusting its invoker, so
        // the strand stays locked until one runs them.
        if(!impl.pending_.empty())
        {
            impl.first_.store(
                impl.pending_.pop_front().release(),
                std::memory_order_release);
            return withdrawal::followed;
        }
        impl.locked_ = false;
        return withdrawal::alone;
    }

    // Gives up queued work that no invoker can be posted to run.
    static void
    abandon_pending(strand_impl& impl) noexcept
    {
        work_item first;
        strand_queue::taken_batch batch;
        {
            std::lock_guard lock(impl_mutex(impl));
            if(!impl.service_.load(std::memory_order_relaxed))
                return;
            first = work_item{
                impl.first_.exchange(nullptr, std::memory_order_acq_rel)};
            batch = impl.pending_.take_all();
            impl.locked_ = false;
        }
        first.reset();
        strand_queue::abandon_batch(batch);
    }

    static void
    do_invoker_resume(work_node* p)
    {
        static constexpr std::size_t max_items = 256;

        auto* impl = static_cast<strand_impl::invoker_node*>(p)->impl;
        // Declared before active_guard so active_guard restores TLS
        // before ref_guard drops the last reference to impl.
        struct release_guard
        {
            strand_impl* impl;
            ~release_guard() noexcept { strand_impl_release(impl); }
        } ref_guard{impl};

        bool repost = false;
        {
            scoped_active_strand active_guard(impl);

            std::size_t ran = 0;
            if(auto* f = impl->first_.exchange(nullptr, std::memory_order_acq_rel))
            {
                ++ran;
                work_item{f}.resume();
            }

            for(;;)
            {
                strand_queue::taken_batch batch;
                {
                    std::lock_guard lock(impl_mutex(*impl));
                    if(!impl->service_.load(std::memory_order_relaxed))
                        return;
                    if(impl->pending_.empty())
                    {
                        impl->locked_ = false;
                        return;
                    }
                    if(ran >= max_items)
                    {
                        repost = true;
                        break;
                    }
                    batch = impl->pending_.take(max_items - ran);
                }
                ran += strand_queue::dispatch_batch(batch);
            }
        }

        if(repost)
        {
            try
            {
                post_invoker(*impl);
            }
            catch(...)
            {
                abandon_pending(*impl);
                throw;
            }
        }
    }

    static void
    do_invoker_destroy(work_node* p) noexcept
    {
        strand_impl_release(
            static_cast<strand_impl::invoker_node*>(p)->impl);
    }

    static void
    post_invoker(strand_impl& impl)
    {
        auto& node = impl.invoker_;
        node.next = nullptr;
        strand_impl_add_ref(&impl);
        work_item w{&node};
        try
        {
            impl.ex_ops_->post(impl.ex_ptr_, std::move(w));
        }
        catch(...)
        {
            std::ignore = w.release();
            strand_impl_release(&impl);
            throw;
        }
    }

protected:
    void
    shutdown() override
    {
        strand_queue::taken_batch doomed;
        {
            std::lock_guard lock(state_->mutex_);
            state_->shutdown_ = true;
            while(auto* p = state_->impl_list_.pop_front())
            {
                std::lock_guard impl_lock(impl_mutex(*p));
                p->locked_ = true;
                if(auto* f = p->first_.exchange(nullptr, std::memory_order_acq_rel))
                    doomed.push(f);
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
    strand_impl& impl,
    work_item& caller_w)
{
    try
    {
        strand_service_impl::post_invoker(impl);
    }
    catch(...)
    {
        using withdrawal = strand_service_impl::withdrawal;
        auto const w = strand_service_impl::withdraw(impl, caller_w);
        if(w == withdrawal::taken)
            return;
        if(w == withdrawal::followed)
        {
            try
            {
                strand_service_impl::post_invoker(impl);
            }
            catch(...)
            {
                strand_service_impl::abandon_pending(impl);
            }
        }
        throw;
    }
}

void
strand_impl_add_ref(strand_impl* impl) noexcept
{
    impl->refs_.fetch_add(1, std::memory_order_relaxed);
}

void
strand_impl_release(strand_impl* impl) noexcept
{
    if(impl->refs_.fetch_sub(1, std::memory_order_acq_rel) == 1)
        delete impl;
}

strand_impl::~strand_impl()
{
    work_item first;
    strand_queue::taken_batch batch;
    if(state_)
    {
        std::lock_guard lock(state_->mutex_);
        if(service_.load(std::memory_order_relaxed))
        {
            state_->impl_list_.remove(this);
            service_.store(nullptr, std::memory_order_relaxed);
        }
        first = work_item{first_.exchange(nullptr, std::memory_order_acq_rel)};
        batch = pending_.take_all();
    }
    else
    {
        first = work_item{first_.exchange(nullptr, std::memory_order_acq_rel)};
        batch = pending_.take_all();
    }
    // Nothing can run these any more: give them up.
    first.reset();
    strand_queue::abandon_batch(batch);
    if(ex_ops_)
        ex_ops_->destroy(ex_ptr_);
    if(on_destroy_)
        on_destroy_->store(true, std::memory_order_release);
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
    auto* top = tl_strand_top;
    if(!top)
        return false;
    if(top->impl == &impl)
        return true;
    for(auto* p = top->prev; p; p = p->prev)
        if(p->impl == &impl)
            return true;
    return false;
}

void
strand_service::
post(
    strand_impl& impl,
    work_item&& w)
{
    if(strand_service_impl::enqueue(impl, std::move(w)))
        post_or_withdraw(impl, w);
}

strand_service&
get_strand_service(execution_context& ctx)
{
    return ctx.use_service<strand_service_impl>();
}

} // namespace detail
} // namespace capy
} // namespace boost
