//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Enforce the physical C++17 boundary at compile time:
// this translation unit models precompiled BDE / ntf-core code and must
// never pull in C++20 coroutine support.
#include "bde_legacy_tu.hpp"

#include <boost/capy/detail/config.hpp>

#if BOOST_CAPY_CXX_VERSION != 201703L
# error "bde_legacy_tu.cpp must be compiled as C++17"
#endif

#ifdef __cpp_impl_coroutine
# error "C++20 coroutines must not be enabled in bde_legacy_tu.cpp"
#endif

#if BOOST_CAPY_HAS_COROUTINES
# error "BOOST_CAPY_HAS_COROUTINES must be 0 in bde_legacy_tu.cpp"
#endif

static_assert(
    sizeof(boost::capy::frame_cb) == 2 * sizeof(void*),
    "frame_cb must match the two-pointer coroutine prefix ABI");
static_assert(
    sizeof(boost::capy::work_node) == 3 * sizeof(void*),
    "work_node must be 3 pointers (frame_cb + next)");
static_assert(
    sizeof(boost::capy::work_item) == sizeof(void*),
    "work_item must be a single pointer RAII handle");
static_assert(
    sizeof(boost::capy::work_queue) == 2 * sizeof(void*),
    "work_queue must be two pointers (head + tail)");

namespace bde_demo {

legacy_io_op::legacy_io_op(
    std::vector<int>& out_log,
    std::mutex& out_mtx,
    int op_id) noexcept
    : boost::capy::work_node{{&do_resume, &do_destroy}, nullptr}
    , log(&out_log)
    , log_mtx(&out_mtx)
    , id(op_id)
{
}

void BOOST_CAPY_CORO_ABI
legacy_io_op::do_resume(boost::capy::frame_cb* p)
{
    auto* self = static_cast<legacy_io_op*>(p);
    self->completed = true;
    std::lock_guard<std::mutex> lk(*self->log_mtx);
    self->log->push_back(self->id);
}

void BOOST_CAPY_CORO_ABI
legacy_io_op::do_destroy(boost::capy::frame_cb* p) noexcept
{
    auto* self = static_cast<legacy_io_op*>(p);
    self->abandoned = true;
}

void submit_legacy_batch(
    boost::capy::executor_ref ex,
    std::pmr::memory_resource* arena,
    legacy_io_op& intrusive_op,
    std::vector<int>& out_log,
    std::mutex& out_mtx,
    int first_cb_id,
    int second_cb_id)
{
    // 1. Arena-allocated callback_work (polymorphic_allocator -> arena)
    ex.post(make_callback_work(arena, [&out_log, &out_mtx, first_cb_id] {
        std::lock_guard<std::mutex> lk(out_mtx);
        out_log.push_back(first_cb_id);
    }));

    // 2. Intrusive zero-allocation legacy_io_op
    ex.post(boost::capy::work_item{&intrusive_op});

    // 3. Second arena-allocated callback_work
    ex.post(make_callback_work(arena, [&out_log, &out_mtx, second_cb_id] {
        std::lock_guard<std::mutex> lk(out_mtx);
        out_log.push_back(second_cb_id);
    }));
}

callback_pool_context::callback_pool_context(std::size_t num_threads)
    : execution_context(this)
    , pool_(num_threads)
{
    pool_.start();
}

callback_pool_context::~callback_pool_context()
{
    shutdown();
    pool_.shutdown();
    destroy();
    pool_.shutdown();
}

void callback_pool_context::join() noexcept
{
    {
        std::unique_lock<std::mutex> lk(work_mtx_);
        work_cv_.wait(lk, [&] {
            return work_count_.load(std::memory_order_acquire) == 0;
        });
    }
    pool_.drain();
}

void callback_pool_context::stop() noexcept
{
    shutdown();
    pool_.request_stop();
}

void callback_pool_executor::post(boost::capy::work_item&& w) const
{
    if(!w)
        return;

    if(ctx_->is_shutdown())
    {
        w.reset();
        return;
    }

    // std::function<void()> (like bdlmt::ThreadPool::Job) requires copyable
    // callables. Allocate the shared box before moving w so a throwing
    // make_shared or enqueue_job leaves w intact in the caller per
    // Executor::post requirements.
    auto holder = std::make_shared<boost::capy::work_item>();
    *holder = std::move(w);
    int rc = 0;
    try
    {
        rc = ctx_->pool_.enqueue_job([holder]() mutable {
            if(*holder)
                holder->resume();
        });
    }
    catch(...)
    {
        w = std::move(*holder);
        throw;
    }
    if(rc != 0)
    {
        // Pool refused queuing (shutting down); unwind/destroy the held item.
        holder->reset();
    }
}

} // namespace bde_demo
