# Demo 4: Real BDE Coexistence with P2300 `std::execution` Senders

## What this demo runs

This demo runs three different async styles through the exact same `capy::work_queue` backed by real BDE allocators (`bslma::TestAllocator` and `bdlma::ConcurrentMultipoolAllocator`):

- A zero-allocation P2300-style `schedule_op` deriving from `capy::work_node`.
- A `callback_work` item allocated from `bdlma::ConcurrentMultipoolAllocator`.
- A 3-level C++20 `capy::task<int>` chain driven by a non-allocation `sender_bridge_op` (`capy::root_work_base`).

It tests both normal completion and abrupt `work_queue` destruction.

## How it protects existing code

A large organization rarely runs only one async model. Some teams maintain callback-driven BDE services, some adopt C++20 coroutines for I/O, and others adopt `std::execution` senders for parallel work graphs.

This architecture does not force every team to rewrite onto one model. Because queueing (`work_node` / `work_queue`), chain lifetime (`chain_state` / `coro_chain`), environment propagation (`await_context`), and completion policy (`resume` vs. `destroy`) are four separate axes, all three models share one execution queue side-by-side. Each team can migrate component-by-component on its own schedule.

## Step-by-step walkthrough

1. **Zero-allocation `schedule_op`.** `schedule_op` derives directly from `capy::work_node`. Calling `start()` posts `work_item{this}` with zero heap allocation. If the queue runs it, `do_resume` calls `set_value`. If the queue shuts down first, `do_destroy` calls `set_stopped`.
2. **Non-allocation `sender_bridge_op`.** `sender_bridge_op` derives from `capy::root_work_base` and embeds `std::optional<capy::task<int>>` and the P2300 receiver inline. `start()` binds the synthetic root handle and launches `root_task -> mid_task -> leaf_task` using `bdlma::ConcurrentMultipoolAllocator`.
3. **Normal FIFO coexistence (Part 4a).** `schedule_op`, `callback_work`, and the yielded `coro_chain` all pass through one `work_queue` in FIFO order: `"sender:set_value"`, `"bde:callback"`, `"coro:set_value=42"`.
4. **Abrupt teardown of a mixed queue (Part 4b).** `root_task` parks at `yield_to_queue`, followed by `schedule_op` and `callback_work`. Destroying `queue_context` calls `shutdown()` and `queue_.clear()`, which calls `work_item::reset()` on all three items before `~work_queue()` runs on an empty queue:
   - `sender_bridge_op` unwinds `c local`, `b local`, `a local` and delivers `coro:set_stopped`.
   - `schedule_op` delivers `sender:set_stopped`.
   - `callback_work` frees back to `bdlma::ConcurrentMultipoolAllocator` without invoking the callback.

## What this demo simplifies

- `mini_exec` provides minimal `set_value`, `set_stopped`, and `set_error` helpers so this example compiles without fetching external `stdexec`.
- `queue_context` is a single-threaded `capy::work_queue` loop so execution and teardown ordering are deterministic.

## Checks and measurements

- Part 4a verifies exact FIFO completion `{"sender:set_value", "bde:callback", "coro:set_value=42"}` and `ta.numBlocksInUse() == 0`.
- Part 4b verifies `cb_ran == false`, `stopped == 2`, unwind order `{"c local", "b local", "a local"}`, and `ta.numBlocksInUse() == 0`.
