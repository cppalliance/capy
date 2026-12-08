# Demo 1: Real BDE C++17 Boundary and Unified FIFO `work_queue`

## What this demo runs

This demo links real Bloomberg BDE libraries (`bslma::TestAllocator`, `bdlma::ConcurrentMultipoolAllocator`, and `bdlmt::ThreadPool`) into two separate compilation units:

- `bde_legacy_tu.cpp` compiles strictly as C++17 against BDE headers with no `<coroutine>` header.
- `demo_1_cxx17_work_queue.cpp` compiles as C++20 with `capy::task<T>` coroutines.

Both units submit work into the same `capy::strand` queue (`work_queue`). The demo also wraps a real `BloombergLP::bdlmt::ThreadPool` as a Capy `Executor` so C++20 coroutines can run on an existing Bloomberg thread pool.

## How it protects existing code

A large C++17 BDE codebase cannot switch every file to C++20 at once. Recompiling millions of lines just to share a thread pool is too costly.

In this design, existing C++17 BDE components sit at a lower physical level than `<coroutine>`. They include only `<boost/capy/ex/work.hpp>` and `<boost/capy/ex/executor_ref.hpp>`. Precompiled C++17 object files, `bslma::Allocator` pools, and `bdlmt::ThreadPool` instances stay intact. New C++20 code plugs into the same execution queue above them without cyclic header dependencies or full-repo rebuilds.

## Step-by-step walkthrough

1. **Enforce the C++17 compile fence.** `bde_legacy_tu.cpp` checks `BOOST_CAPY_CXX_VERSION == 201703L` and fails with `#error` if `__cpp_impl_coroutine` or `BOOST_CAPY_HAS_COROUTINES` is defined.
2. **Verify the ABI and allocator base class.** Using only C++17 `ex/work.hpp` headers, `bde_legacy_tu.cpp` verifies `work_node` (24 bytes on 64-bit, standard-layout), `work_item` (8 bytes), `work_queue` (16 bytes), and that `BloombergLP::bslma::Allocator` derives from `std::pmr::memory_resource`.
3. **Share one `bdlma::ConcurrentMultipoolAllocator`.** `demo_1_cxx17_work_queue.cpp` passes `&multipool` (backed by `bslma::TestAllocator`) to both `capy::thread_pool::set_frame_allocator(&multipool)` and `submit_legacy_batch(...)` in the C++17 BDE unit.
4. **Mix C++17 and C++20 items in one FIFO queue.** `demo_1_cxx17_work_queue.cpp` posts `record_coro(..., 100)`, calls `submit_legacy_batch(...)` (posting `callback_work` `201`, intrusive `legacy_io_op` `202`, and `callback_work` `203`), and posts `record_coro(..., 300)`. The strand runs `{100, 201, 202, 203, 300}` in exact order.
5. **Run C++20 coroutines on `bdlmt::ThreadPool`.** `bdlmt_pool_executor` wraps `BloombergLP::bdlmt::ThreadPool`. Because `bdlmt::ThreadPool::Job` (`bsl::function<void()>`) requires copyable callables and `work_item` is move-only, `post(work_item&&)` allocates a `std::shared_ptr<capy::work_item>` from `bslma::Allocator`. When `bdlmt::ThreadPool::shutdown()` pops and destroys unexecuted jobs from `d_queue`, `~work_item()` calls `reset()` and unwinds the parked coroutine frame cleanly.

## What this demo simplifies

- `bdlmt_pool_executor::dispatch()` always forwards to `post()` because `bdlmt::ThreadPool` does not expose a `running_in_this_thread()` check.
- Wrapping `work_item` in `std::allocate_shared` adds one BDE-allocated control block when posting to `bdlmt::ThreadPool`. Posting directly to `capy::thread_pool` or `capy::strand` avoids that allocation completely.

## Checks and measurements

- `static_assert(capy::Executor<bde_demo::bdlmt_pool_executor>)` passes at compile time.
- Part 1a verifies `log == {100, 201, 202, 203, 300}` and `ta.numBlocksInUse() == 0` when `multipool` goes out of scope.
- Part 1b verifies `double_value(21) == 42` on `drain()`, and verifies `coro_unwound == 1`, `!body_ran`, and `ta.numBlocksInUse() == 0` when `bdlmt::ThreadPool::shutdown()` drops a queued coroutine.
