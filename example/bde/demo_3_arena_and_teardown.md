# Demo 3: Real BDE Arena Propagation and Mid-Flight Teardown

## What this demo runs

This demo tests two requirements for large BDE systems using real BDE allocators (`bdlma::BufferedSequentialAllocator` and `bslma::TestAllocator`):

- **Part 3a:** Real BDE allocators allocate and track coroutine frames through a 3-level call chain (`outer_a -> middle_b -> leaf_c`) with zero `Allocator` or `Environment` template parameters on `task<T>`.
- **Part 3b:** A 3-level coroutine chain (`root -> a -> b -> c`) suspends on `test::stream::read_some()` and is destroyed mid-flight when the execution context shuts down.

## How it protects existing code

Large BDE systems already use `bslma::Allocator` and `bdlma` arena allocators to keep related objects close in memory and catch leaks in unit tests.

Because `BloombergLP::bslma::Allocator` derives from `std::pmr::memory_resource`, any existing BDE allocator plugs directly into `run_async` and `run` with zero adapter code. If a coroutine type placed the allocator or environment into its template signature (like `task<int, MyAlloc, MyEnv>`), every header in the codebase would break whenever an allocation strategy changed. Here, `task<int>` stays a single 8-byte pointer (`sizeof(task<int>) == sizeof(void*)`), and `chain_state` guarantees that shutting down mid-flight never leaks a frame or skips a destructor.

## Step-by-step walkthrough

1. **Keep `task<T>` free of allocator template parameters.** `static_assert` verifies `sizeof(capy::task<int>) == sizeof(void*)` and `sizeof(capy::task<void>) == sizeof(void*)`.
2. **Propagate real BDE allocators through `run_async` and `run`.** `run_async(ex, &arena, ...)(outer_a(...))` installs `bdlma::BufferedSequentialAllocator` (backed by a 4 KB stack `char` array) for `outer_a`. Inside `outer_a`, `co_await capy::run(&sub_arena)(middle_b(...))` switches to `bslma::TestAllocator` for `middle_b` and `leaf_c`, then restores `arena` when `middle_b` returns.
3. **Measure arena usage directly.** `ta_outer_backing.numAllocations() == 0` proves `bdlma::BufferedSequentialAllocator` served the outer frames from the stack buffer with zero heap overflow, while `sub_arena` records `numBlocksInUse() == 0`.
4. **Suspend a 3-level stack mid-flight.** In Part 3b, `teardown_a -> teardown_b -> teardown_c` suspends inside `test::stream::read_some()`. Each frame holds a move-only `raii_note` guard on both its parameter and local stack.
5. **Unwind innermost-first on shutdown.** When `loop_context` is destroyed while `coro_chain` sits in its `work_queue`, `~loop_context()` calls `shutdown()` and `queue_.clear()`, which calls `work_item::reset()` and `chain_state::abandon()`. Because `is_shutdown()` is already `true`, `abandon()` destroys `root_` in place, unwinding `c local`, `c param`, `b local`, `b param`, `a local`, `a param`, and finally `handler` without ever calling the completion body.

## What this demo simplifies

- Part 3b uses single-threaded `loop_context` because `capy::test::stream` requires both stream ends on one thread; `capy::thread_pool` and `capy::strand` use the exact same `work_queue` and `chain_state::abandon()` mechanics.

## Checks and measurements

- `sizeof(capy::task<int>) == sizeof(void*)` and `sizeof(capy::task<void>) == sizeof(void*)`.
- Part 3a verifies `ta_outer_backing.numAllocations() == 0`, `sub_arena.numBlocksInUse() == 0`, and 64 single-thread recycling iterations via `get_recycling_memory_resource()`.
- Part 3b verifies the exact teardown order `{"c local", "c param", "b local", "b param", "a local", "a param", "handler"}` and `ta_unwind.numBlocksInUse() == 0`.
