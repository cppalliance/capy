# Demo 3: `bslma`-Style Arena Propagation and Mid-Flight Teardown

## What this demo runs

This demo tests two requirements for large systems:

- **Part 3a:** Existing `pmr` arenas (`counting_pmr_arena`) allocate and recycle coroutine frames through a 3-level call chain (`outer_a -> middle_b -> leaf_c`) with zero `Allocator` or `Environment` template parameters on `task<T>`.
- **Part 3b:** A 3-level coroutine chain (`root -> a -> b -> c`) suspends on `test::stream::read_some()` and is destroyed mid-flight when the execution context shuts down.

## How it protects existing code

Large C++ systems already use arena and pool allocators (such as `bslma::Allocator`, which derives from `std::pmr::memory_resource`) to keep related objects close in memory and track leaks.

If a coroutine type puts the allocator or environment into its template signature (like `task<int, MyAlloc, MyEnv>`), every header in the codebase has to change whenever an allocation strategy changes. Here, `task<int>` stays a single 8-byte pointer (`sizeof(task<int>) == sizeof(void*)`). Existing arenas control coroutine frames automatically through thread-local propagation, and `chain_state` guarantees that shutting down with work in flight never leaks a frame or skips a destructor.

## Step-by-step walkthrough

1. **Keep `task<T>` free of allocator template parameters.** `static_assert` verifies `sizeof(capy::task<int>) == sizeof(void*)` and `sizeof(capy::task<void>) == sizeof(void*)`.
2. **Propagate arenas through `run_async` and `run`.** `run_async(ex, &arena, ...)(outer_a(...))` installs `arena` for `outer_a`. Inside `outer_a`, `co_await capy::run(&sub_arena)(middle_b(...))` switches the active arena for `middle_b` and `leaf_c`, then restores `arena` when `middle_b` returns.
3. **Measure arena usage directly.** Both `arena` and `sub_arena` serve every coroutine frame from their 4 KB stack buffers with zero OS heap fallback calls (`heap_fallbacks() == 0`) and return to `in_use() == 0`.
4. **Suspend a 3-level stack mid-flight.** In Part 3b, `teardown_a -> teardown_b -> teardown_c` suspends inside `test::stream::read_some()`. Each frame holds a move-only `raii_note` guard on both its parameter and local stack.
5. **Unwind innermost-first on shutdown.** When the execution context (`loop_context`) is destroyed while the `coro_chain` sits in its `work_queue`, `~loop_context()` calls `shutdown()` and `queue_.clear()`, which calls `work_item::reset()` and `chain_state::abandon()`. Because `is_shutdown()` is already `true`, `abandon()` destroys `root_` in place, unwinding `c local`, `c param`, `b local`, `b param`, `a local`, `a param`, and finally `handler` without ever invoking the completion body.

## What this demo simplifies

- `counting_pmr_arena` models `bslma::TestAllocator` + `bdlma::BufferedSequentialAllocator` with a stack buffer and atomic counters.
- Part 3b uses single-threaded `loop_context` because `capy::test::stream` requires both stream ends on one thread; `capy::thread_pool` and `capy::strand` use the exact same `work_queue` and `chain_state::abandon()` mechanics.

## Checks and measurements

- `sizeof(capy::task<int>) == sizeof(void*)` and `sizeof(capy::task<void>) == sizeof(void*)`.
- Part 3a verifies `arena.in_use() == 0`, `sub_arena.in_use() == 0`, `heap_fallbacks() == 0`, and 64 steady-state runs via `get_recycling_memory_resource()`.
- Part 3b verifies the exact teardown order `{"c local", "c param", "b local", "b param", "a local", "a param", "handler"}` and `arena.in_use() == 0`.
