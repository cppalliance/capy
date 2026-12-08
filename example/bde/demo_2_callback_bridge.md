# Demo 2: Real BDE Callback Caller Driving `capy::task<T>` Over `test::stream`

## What this demo runs

This demo shows a plain non-coroutine BDE callback function (`legacy_rpc_echo`, using `bsl::function` and `bslma::TestAllocator`) launching a C++20 coroutine I/O function (`echo_step`). It uses `capy::test::make_stream_pair()` and `capy::test::fuse` for deterministic in-memory I/O and fault injection.

## How it protects existing code

In a large existing BDE codebase, the callers at the top of the stack (RPC servers, timers, event callbacks) accept `bsl::function` callbacks and do not return `task<T>`. Changing every caller signature across thousands of files is too expensive.

`capy::root_work_base` solves this at the boundary. You can upgrade a leaf I/O helper to a clean C++20 coroutine (`auto [ec, n] = co_await stream.read_some(...)`) while `legacy_rpc_echo` keeps its exact `bsl::function` callback signature. Upper layers never see `<coroutine>` or `task<T>`, and the bridge allocates no extra trampoline coroutine frame.

## Step-by-step walkthrough

1. **Keep the legacy caller API unchanged.** `legacy_rpc_echo` takes an executor, a `BloombergLP::bslma::Allocator*`, a `capy::any_stream&`, and `bsl::function` callbacks.
2. **Bridge with a synthetic `frame_cb` root handle.** `async_callback_op` derives from `capy::root_work_base<async_callback_op>` (which derives privately from `capy::frame_cb` and embeds `chain_state` and `await_context`). It installs `bslma::Allocator*` (which derives from `std::pmr::memory_resource`) in thread-local storage, constructs `echo_step(stream)`, binds `root_work_base`'s `frame_cb::handle()` via `bind_chain(...)`, and calls `detail::call_await_suspend`.
3. **Run real chunked I/O and error-code paths.** `echo_step` suspends on `stream.read_some(...)` until a posted `callback_work` item feeds `"hello bde\n"`. `echo_step` uppercases the bytes, writes them back, and returns `capy::results<std::size_t>` (no thrown exception for normal I/O errors).
4. **Return results and clean up in order.** `on_resume()` is `noexcept`: it captures any `std::exception_ptr` inside a scope guard, destroys the `task` frame and frees `async_callback_op` via `alloc->deleteObject(this)`, and then invokes the `bsl::function` callback.
5. **Test every failure point and abrupt teardown.** `test::fuse::armed(...)` injects failures at every `read_some` and `write_some` point (first via error codes, then via exceptions). Part 2c destroys `loop_context` while `echo_step` is still suspended, verifying `on_abandon()` unwinds the task and returns all blocks to `bslma::TestAllocator` without calling `on_reply`.

## What this demo simplifies

- `loop_context` is a minimal single-threaded `capy::work_queue` loop because `capy::test::stream` requires both stream ends to run on one thread.
- `bde_error` wraps `std::error_code` as a small stand-in for `-fno-exceptions` error structs such as `ntsa::Error`.

## Checks and measurements

- Part 2a verifies `reply_bytes == 10`, `!reply_err`, `peer.data() == "HELLO BDE\n"`, and `ta.numBlocksInUse() == 0`.
- Part 2b verifies `test::fuse::armed` passes both error-code and exception injection phases with `ta.numBlocksInUse() == 0`.
- Part 2c verifies `!reply_called`, `abandon_called == true`, and `ta.numBlocksInUse() == 0` when the loop shuts down mid-operation.
