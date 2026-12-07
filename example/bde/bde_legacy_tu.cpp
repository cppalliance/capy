//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Enforce the physical C++17 boundary at compile time:
// this translation unit compiles against real BDE headers as C++17 and must
// never pull in C++20 coroutine support.
#include "bde_legacy_tu.hpp"

#include <boost/capy/detail/config.hpp>

#include <bslma_default.h>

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
static_assert(
    std::is_base_of<
        std::pmr::memory_resource,
        BloombergLP::bslma::Allocator>::value,
    "bslma::Allocator must derive from std::pmr::memory_resource");

#if defined(_WIN32) && defined(__clang__) && !defined(BSLS_LIBRARYFEATURES_FORCE_ABI_ENABLED)
// Windows Clang compiles BDE in C++20 mode (std::span avoids bslstl_span.h's
// C++17 enum narrowing collision), while this TU compiles strictly as C++17.
// No bsl::span or bsl::string_view types cross this boundary.
namespace BloombergLP {
extern const char* bsls_libraryfeatures_CPP17_ABI;
const char* bsls_libraryfeatures_CPP17_ABI = "clang-win-cxx17-bridge";
} // namespace BloombergLP
#endif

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
    BloombergLP::bslma::Allocator* alloc,
    legacy_io_op& intrusive_op,
    std::vector<int>& out_log,
    std::mutex& out_mtx,
    int first_cb_id,
    int second_cb_id)
{
    // 1. BDE-allocated callback_work (bslma::Allocator::deleteObject on completion)
    ex.post(make_callback_work(alloc, [&out_log, &out_mtx, first_cb_id] {
        std::lock_guard<std::mutex> lk(out_mtx);
        out_log.push_back(first_cb_id);
    }));

    // 2. Intrusive zero-allocation legacy_io_op
    ex.post(boost::capy::work_item{&intrusive_op});

    // 3. Second BDE-allocated callback_work
    ex.post(make_callback_work(alloc, [&out_log, &out_mtx, second_cb_id] {
        std::lock_guard<std::mutex> lk(out_mtx);
        out_log.push_back(second_cb_id);
    }));
}

bdlmt_pool_context::bdlmt_pool_context(
    int num_threads,
    BloombergLP::bslma::Allocator* basicAllocator)
    : execution_context(this)
    , alloc_(BloombergLP::bslma::Default::allocator(basicAllocator))
    , pool_(
        BloombergLP::bslmt::ThreadAttributes(alloc_),
        num_threads,
        num_threads,
        1000,
        alloc_)
{
    check(pool_.start() == 0);
}

bdlmt_pool_context::~bdlmt_pool_context()
{
    shutdown();
    pool_.shutdown();
    destroy();
    pool_.shutdown();
}

void bdlmt_pool_context::join() noexcept
{
    {
        std::unique_lock<std::mutex> lk(work_mtx_);
        work_cv_.wait(lk, [&] {
            return work_count_.load(std::memory_order_acquire) == 0;
        });
    }
    pool_.drain();
}

void bdlmt_pool_context::stop() noexcept
{
    shutdown();
    pool_.shutdown();
}

void bdlmt_pool_executor::post(boost::capy::work_item&& w) const
{
    if(!w)
        return;

    if(ctx_->is_shutdown())
    {
        w.reset();
        return;
    }

    // bdlmt::ThreadPool::Job (bsl::function<void()>) requires copyable
    // callables. Allocate the shared work_item box from ctx_->alloc_ before
    // moving w so a throwing allocation or enqueueJob leaves w intact in
    // the caller per Executor::post requirements.
    std::pmr::polymorphic_allocator<boost::capy::work_item> pmr_alloc(
        ctx_->alloc_);
    auto holder = std::allocate_shared<boost::capy::work_item>(pmr_alloc);
    *holder = std::move(w);

    int rc = 0;
    try
    {
        bsl::function<void()> job(
            bsl::allocator_arg,
            ctx_->alloc_,
            [holder]() mutable {
                if(*holder)
                    holder->resume();
            });
        rc = ctx_->pool_.enqueueJob(
            BloombergLP::bslmf::MovableRefUtil::move(job));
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
