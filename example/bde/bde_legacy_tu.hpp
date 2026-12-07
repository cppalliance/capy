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

#include "bde_mock_runtime.hpp"

#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/executor_ref.hpp>
#include <boost/capy/ex/work.hpp>
#if BOOST_CAPY_HAS_COROUTINES
# include <boost/capy/ex/coro_chain.hpp>
# include <coroutine>
#endif

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <new>
#include <utility>
#include <vector>

namespace bde_demo {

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

// Arena-allocated callable wrapper deriving from work_node.
// Mirrors Section 4 of work-execution.md.
template<class F>
struct callback_work final : boost::capy::work_node
{
    std::pmr::memory_resource* mr_;
    F fn_;

    template<class G>
    callback_work(std::pmr::memory_resource* mr, G&& fn)
        : boost::capy::work_node{{&do_resume, &do_destroy}, nullptr}
        , mr_(mr)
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
                auto* mr = ptr->mr_;
                ptr->~callback_work();
                mr->deallocate(ptr, sizeof(callback_work), alignof(callback_work));
            }
        } g{self};
        F local(std::move(self->fn_));
        local();
    }

    static void BOOST_CAPY_CORO_ABI do_destroy(boost::capy::frame_cb* p) noexcept
    {
        auto* self = static_cast<callback_work*>(p);
        auto* mr = self->mr_;
        self->~callback_work();
        mr->deallocate(self, sizeof(callback_work), alignof(callback_work));
    }
};

template<class F>
boost::capy::work_item
make_callback_work(std::pmr::memory_resource* mr, F&& fn)
{
    using node_t = callback_work<std::decay_t<F>>;
    void* raw = mr->allocate(sizeof(node_t), alignof(node_t));
    try
    {
        auto* node = ::new(raw) node_t(mr, std::forward<F>(fn));
        return boost::capy::work_item{node};
    }
    catch(...)
    {
        mr->deallocate(raw, sizeof(node_t), alignof(node_t));
        throw;
    }
}

// Compiled inside the C++17 translation unit (bde_legacy_tu.cpp).
// Submits both an intrusive legacy_io_op and arena-allocated callback_work items
// into any Capy executor without including <coroutine>.
void submit_legacy_batch(
    boost::capy::executor_ref ex,
    std::pmr::memory_resource* arena,
    legacy_io_op& intrusive_op,
    std::vector<int>& out_log,
    std::mutex& out_mtx,
    int first_cb_id,
    int second_cb_id);

class callback_pool_executor;

// Capy execution_context backed by a copyable-callable callback_thread_pool
// (modeling bdlmt::ThreadPool).
class callback_pool_context : public boost::capy::execution_context
{
    friend class callback_pool_executor;

    callback_thread_pool pool_;
    std::mutex work_mtx_;
    std::condition_variable work_cv_;
    std::atomic<std::size_t> work_count_{0};

public:
    explicit callback_pool_context(std::size_t num_threads = 2);
    ~callback_pool_context();

    callback_pool_context(callback_pool_context const&) = delete;
    callback_pool_context& operator=(callback_pool_context const&) = delete;

    void join() noexcept;
    void stop() noexcept;

    callback_pool_executor get_executor() noexcept;
};

// Capy Executor wrapper over callback_pool_context.
// Usable from both C++17 (post) and C++20 (dispatch + post).
class callback_pool_executor
{
    friend class callback_pool_context;

    callback_pool_context* ctx_ = nullptr;

    explicit callback_pool_executor(callback_pool_context& ctx) noexcept
        : ctx_(&ctx)
    {
    }

public:
    callback_pool_executor() = default;

    callback_pool_context& context() const noexcept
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

    bool operator==(callback_pool_executor const& other) const noexcept
    {
        return ctx_ == other.ctx_;
    }
};

inline callback_pool_executor
callback_pool_context::get_executor() noexcept
{
    return callback_pool_executor{*this};
}

} // namespace bde_demo

#endif
