//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef CAPY_EXAMPLE_BDE_LEGACY_TU_HPP
#define CAPY_EXAMPLE_BDE_LEGACY_TU_HPP

#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/executor_ref.hpp>
#include <boost/capy/ex/work.hpp>
#if BOOST_CAPY_HAS_COROUTINES
# include <boost/capy/ex/coro_chain.hpp>
# include <coroutine>
#endif

#include <bdlmt_threadpool.h>
#include <bsl_functional.h>
#include <bsl_memory_resource.h>
#include <bslma_allocator.h>
#include <bslmt_threadattributes.h>

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <new>
#include <system_error>
#include <utility>
#include <vector>

namespace bde_demo {

// Active invariant check that remains enabled even when NDEBUG is defined.
inline void check(bool cond) noexcept
{
    if(!cond)
        std::abort();
}

// Lightweight error struct wrapping std::error_code in -fno-exceptions style.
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

// Intrusive zero-allocation operation node living in a C++17 BDE/NTF object.
// Size is 24 bytes on 64-bit platforms (frame_cb + next pointer) plus user fields.
struct legacy_io_op : boost::capy::work_node
{
    std::vector<int>* log = nullptr;
    std::mutex* log_mtx = nullptr;
    int id = 0;
    bool completed = false;
    bool abandoned = false;

    static void BOOST_CAPY_CORO_ABI do_resume(boost::capy::frame_cb* p);
    static void BOOST_CAPY_CORO_ABI do_destroy(boost::capy::frame_cb* p) noexcept;

    legacy_io_op(
        std::vector<int>& out_log,
        std::mutex& out_mtx,
        int op_id) noexcept;
};

// BDE-allocated callable wrapper deriving from work_node.
// Allocates via BloombergLP::bslma::Allocator* (which also IS-A
// std::pmr::memory_resource*).
template<class F>
struct callback_work final : boost::capy::work_node
{
    BloombergLP::bslma::Allocator* alloc_;
    F fn_;

    template<class G>
    callback_work(BloombergLP::bslma::Allocator* alloc, G&& fn)
        : boost::capy::work_node{{&do_resume, &do_destroy}, nullptr}
        , alloc_(alloc)
        , fn_(std::forward<G>(fn))
    {
    }

    static void BOOST_CAPY_CORO_ABI do_resume(boost::capy::frame_cb* p)
    {
        auto* self = static_cast<callback_work*>(p);
        struct guard
        {
            callback_work* ptr;
            ~guard()
            {
                ptr->alloc_->deleteObject(ptr);
            }
        } g{self};
        F local(std::move(self->fn_));
        local();
    }

    static void BOOST_CAPY_CORO_ABI do_destroy(boost::capy::frame_cb* p) noexcept
    {
        auto* self = static_cast<callback_work*>(p);
        self->alloc_->deleteObject(self);
    }
};

template<class F>
boost::capy::work_item
make_callback_work(BloombergLP::bslma::Allocator* alloc, F&& fn)
{
    using node_t = callback_work<std::decay_t<F>>;
    auto* node = new (*alloc) node_t(alloc, std::forward<F>(fn));
    return boost::capy::work_item{node};
}

// Compiled inside the C++17 translation unit (bde_legacy_tu.cpp).
// Submits both an intrusive legacy_io_op and BDE-allocated callback_work items
// into any Capy executor without including <coroutine>.
void submit_legacy_batch(
    boost::capy::executor_ref ex,
    BloombergLP::bslma::Allocator* alloc,
    legacy_io_op& intrusive_op,
    std::vector<int>& out_log,
    std::mutex& out_mtx,
    int first_cb_id,
    int second_cb_id);

class bdlmt_pool_executor;

// Capy execution_context backed by a real BloombergLP::bdlmt::ThreadPool.
class bdlmt_pool_context : public boost::capy::execution_context
{
    friend class bdlmt_pool_executor;

    BloombergLP::bslma::Allocator* alloc_;
    BloombergLP::bdlmt::ThreadPool pool_;
    std::mutex work_mtx_;
    std::condition_variable work_cv_;
    std::atomic<std::size_t> work_count_{0};

public:
    explicit bdlmt_pool_context(
        int num_threads = 2,
        BloombergLP::bslma::Allocator* basicAllocator = nullptr);
    ~bdlmt_pool_context();

    bdlmt_pool_context(bdlmt_pool_context const&) = delete;
    bdlmt_pool_context& operator=(bdlmt_pool_context const&) = delete;

    void join() noexcept;
    void stop() noexcept;

    BloombergLP::bdlmt::ThreadPool& pool() noexcept
    {
        return pool_;
    }

    bdlmt_pool_executor get_executor() noexcept;
};

// Capy Executor wrapper over BloombergLP::bdlmt::ThreadPool.
// Usable from both C++17 (post) and C++20 (dispatch + post).
class bdlmt_pool_executor
{
    friend class bdlmt_pool_context;

    bdlmt_pool_context* ctx_ = nullptr;

    explicit bdlmt_pool_executor(bdlmt_pool_context& ctx) noexcept
        : ctx_(&ctx)
    {
    }

public:
    bdlmt_pool_executor() = default;

    bdlmt_pool_context& context() const noexcept
    {
        return *ctx_;
    }

    void on_work_started() const noexcept
    {
        ctx_->work_count_.fetch_add(1, std::memory_order_relaxed);
    }

    void on_work_finished() const noexcept
    {
        if(ctx_->work_count_.fetch_sub(1, std::memory_order_acq_rel) == 1)
        {
            std::lock_guard<std::mutex> lk(ctx_->work_mtx_);
            ctx_->work_cv_.notify_all();
        }
    }

#if BOOST_CAPY_HAS_COROUTINES
    std::coroutine_handle<> dispatch(boost::capy::coro_chain&& c) const
    {
        post(std::move(c));
        return std::noop_coroutine();
    }
#endif

    void post(boost::capy::work_item&& w) const;

    bool operator==(bdlmt_pool_executor const& other) const noexcept
    {
        return ctx_ == other.ctx_;
    }
};

inline bdlmt_pool_executor
bdlmt_pool_context::get_executor() noexcept
{
    return bdlmt_pool_executor{*this};
}

} // namespace bde_demo

#endif
