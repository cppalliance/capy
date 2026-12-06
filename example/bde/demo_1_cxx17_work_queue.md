# Demo 1: C++17 Boundary and Unified FIFO `work_queue`

## What this demo runs

This demo connects two separate compilation units into one program:

- `bde_legacy_tu.cpp` compiles strictly as C++17 with no `<coroutine>` header.
- `demo_1_cxx17_work_queue.cpp` compiles as C++20 with `capy::task<T>` coroutines.

Both units submit work into the same `capy::strand` and `capy::thread_pool` queue (`work_queue`). The demo also wraps a legacy `std::function<void()>` worker pool as a Capy `Executor` so C++20 coroutines can run on an existing thread pool.

## How it protects existing code

A large C++17 codebase cannot switch every file to C++20 at once. Recompiling millions of lines just to share a thread pool is too costly.

In this design, existing C++17 libraries sit at a lower physical level than `<coroutine>`. They include only `<boost/capy/ex/work.hpp>` and `<boost/capy/ex/executor_ref.hpp>`. Precompiled C++17 object files stay intact. New C++20 code plugs into the same execution queue above them without cyclic header dependencies or full-repo rebuilds.

## Step-by-step walkthrough

1. **Enforce the C++17 compile fence.** `bde_legacy_tu.cpp` checks `BOOST_CAPY_CXX_VERSION == 201703L` and fails with `#error` if `__cpp_impl_coroutine` or `BOOST_CAPY_HAS_COROUTINES` is defined.
2. **Pin the ABI layout at compile time.** Static assertions verify `frame_cb` (2 pointers, 16 bytes on 64-bit), `work_node` (3 pointers, 24 bytes), `work_item` (1 pointer, 8 bytes), and `work_queue` (2 pointers, 16 bytes).
3. **Define two C++17 work types.** `legacy_io_op` derives directly from `work_node` for zero-allocation intrusive operations. `callback_work<F>` also derives from `work_node` and allocates itself from a `std::pmr::memory_resource*` arena.
4. **Mix C++17 and C++20 items in one FIFO queue.** `demo_1_cxx17_work_queue.cpp` posts `record_coro(..., 100)`, calls `submit_legacy_batch(...)` in the C++17 library (posting items `201`, `202`, `203`), and posts `record_coro(..., 300)`. Every item enters the same `work_queue` with no pointer-tagging, so the strand runs `{100, 201, 202, 203, 300}` in exact submission order.
5. **Run C++20 coroutines on a legacy callback pool.** `callback_pool_executor` wraps `callback_thread_pool` (modeled on `bdlmt::ThreadPool`). Because `std::function<void()>` requires copyable callables and `work_item` is move-only, `post(work_item&&)` stores the `work_item` in a `std::shared_ptr<capy::work_item>`. When `stop()` drops unexecuted jobs from the queue, destroying the `shared_ptr` calls `~work_item()`, which calls `reset()` and unwinds the parked coroutine frame cleanly.

## What this demo simplifies

- `callback_thread_pool` models `bdlmt::ThreadPool` with `std::mutex`, `std::condition_variable`, and `std::deque<std::function<void()>>` instead of linking BDE libraries.
- `counting_pmr_arena` models `bslma::TestAllocator` + `bdlma::BufferedSequentialAllocator` with a stack buffer and atomic counters.
- Wrapping `work_item` in `std::shared_ptr` adds one control-block allocation when posting to a copyable `std::function` queue. Posting directly to `capy::thread_pool` or `capy::strand` avoids that allocation completely.

## Checks and measurements

- `static_assert(capy::Executor<bde_demo::callback_pool_executor>)` passes at compile time.
- Part 1a verifies `log == {100, 201, 202, 203, 300}`, `arena.in_use() == 0`, `arena.allocs() == arena.deallocs()`, and `arena.heap_fallbacks() == 0`.
- Part 1b verifies `double_value(21) == 42` on normal drain, and verifies `coro_unwound == 1` with `arena.in_use() == 0` when `abort_pool.stop()` drops a queued coroutine.
