# Demo 2: Callback Caller Driving `capy::task<T>` Over `test::stream`

## What this demo runs

This demo shows a plain non-coroutine callback function (`legacy_rpc_echo`) launching a C++20 coroutine I/O function (`echo_step`). It uses `capy::test::make_stream_pair()` and `capy::test::fuse` for deterministic in-memory I/O and fault injection.

## How it protects existing code

In a large existing codebase, the callers at the top of the stack (RPC servers, timers, event callbacks) do not return `task<T>`. Changing every caller signature across thousands of files is too expensive.

`capy::root_work_base` solves this at the boundary. You can upgrade a leaf I/O helper to a clean C++20 coroutine (`auto [ec, n] = co_await stream.read_some(...)`) while `legacy_rpc_echo` keeps its exact callback signature. Upper layers never see `<coroutine>` or `task<T>`, and the bridge allocates no extra trampoline coroutine frame.

## Step-by-step walkthrough

1. **Keep the legacy caller API unchanged.** `legacy_rpc_echo` takes an executor, an arena, a `capy::any_stream&`, and a plain `std::function<void(bde_error, std::size_t)>` callback.
2. **Bridge without a trampoline coroutine.** `async_callback_op` derives from `capy::root_work_base<async_callback_op>` (`frame_cb` + `chain_state` + `await_context`). It installs the caller's arena in thread-local storage, constructs `echo_step(stream)`, binds the synthetic `frame_cb` root handle via `bind_chain(...)`, and calls `detail::call_await_suspend`.
3. **Run real chunked I/O and error-code paths.** `echo_step` suspends on `stream.read_some(...)` until a posted C++17 `callback_work` item feeds `"hello bde\n"`. `echo_step` uppercases the bytes, writes them back, and returns `capy::results<std::size_t>` (no thrown exception for normal I/O errors).
4. **Return results and clean up in order.** When `echo_step` completes, `on_resume()` moves the result out, destroys the `task` frame and `async_callback_op` back into `counting_pmr_arena`, and then calls the user callback.
5. **Test every failure point and abrupt teardown.** `test::fuse::armed(...)` injects failures at every `read_some` and `write_some` point (first via error codes, then via exceptions). Part 2c also destroys `loop_context` while `echo_step` is still suspended, verifying `on_abandon()` unwinds the task and frees the arena without calling `on_reply`.

## What this demo simplifies

- `loop_context` is a minimal single-threaded `capy::work_queue` loop because `capy::test::stream` requires both stream ends to run on one thread.
- `bde_error` wraps `std::error_code` as a small stand-in for `-fno-exceptions` error structs such as `ntsa::Error`.
- `legacy_rpc_echo` uses `std::function` for readability; production BDE code can pass a function pointer + `void*` or a move-only callback with the same `async_callback_op` template.

## Checks and measurements

- Part 2a verifies `reply_bytes == 10`, `!reply_err`, `peer.data() == "HELLO BDE\n"`, and `arena.in_use() == 0`.
- Part 2b verifies `test::fuse::armed` passes both error-code and exception injection phases with `arena.in_use() == 0`.
- Part 2c verifies `!reply_called`, `abandon_called == true`, and `arena.in_use() == 0` when the loop shuts down mid-operation.
