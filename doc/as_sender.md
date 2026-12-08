# Zero-Allocation Sender-to-Awaitable Bridge

Every ContextAwaitable ever written - timers, mutexes, channels, semaphores,
file I/O, sockets, database queries, HTTP clients - is now consumable
by a sender pipeline. No coroutine frame. No heap allocation. Zero cost.

## What This Is

`as_sender` wraps any ContextAwaitable in a P2300-compliant sender. A
receiver attaches to the sender through `connect`. When `start` is
called, the operation state drives the awaitable protocol directly -
`await_ready`, `await_suspend`, `await_resume` - without ever creating
a coroutine.

The awaitable does not know it is talking to a sender. It sees a
`coroutine_handle<>` and an `await_context*`, exactly as it would from a
coroutine. The awaitable's code does not change. Not one line.

```cpp
// Wrap any ContextAwaitable as a sender
auto sndr = as_sender(stream.read_some(buf));

// Attach a receiver and start the operation
auto op = connect(std::move(sndr), my_receiver);
start(op);
```

## How It Works

The bridge rests on a single observation: all three major compilers (MSVC, GCC, Clang) start a C++20 coroutine frame with two function pointers:

```cpp
struct coroutine_frame {
    void (*resume)(coroutine_frame*);
    void (*destroy)(coroutine_frame*);
    // ... promise, locals, state ...
};
```

When you call `handle.resume()`, the compiler invokes the `resume` slot at offset zero with the frame address; calling `handle.destroy()` invokes the `destroy` slot.

Capy encapsulates that prefix behind an opaque, immovable base class `capy::frame_cb` (`include/boost/capy/ex/frame_cb.hpp`, modeled on [P4126R2](https://isocpp.org/files/papers/P4126R2.pdf)) paired with `capy::root_work_base<Derived>` (`include/boost/capy/ex/root_promise_base.hpp`):

```cpp
template<void (*Resume)(frame_cb*), void (*Destroy)(frame_cb*) noexcept>
    requires (/* Resume and Destroy are non-null */)
struct frame_cb_target {};

class frame_cb
{
    // private two-pointer prefix (with compile-time fastcall shim on 32-bit x86 Clang)

protected:
    ~frame_cb() = default;

public:
    template<void (*Resume)(frame_cb*), void (*Destroy)(frame_cb*) noexcept>
    explicit constexpr frame_cb(frame_cb_target<Resume, Destroy>) noexcept;

    frame_cb(frame_cb const&) = delete;
    frame_cb& operator=(frame_cb const&) = delete;

    [[nodiscard]] std::coroutine_handle<> handle() noexcept;
};
```

Two pointers. Sixteen bytes on a 64-bit platform. Through `root_work_base`, the sender's immovable operation state derives privately from `capy::frame_cb` and binds its completion callbacks at compile time via `capy::frame_cb_target<&on_resume, &on_destroy>{}`. `frame_cb_target` enforces non-null pointers and a non-throwing `Destroy` callback at compile time, `~frame_cb()` is `protected` and trivial (keeping derived operation states `constinit`-friendly), and passing `Resume` and `Destroy` as template arguments lets `frame_cb` store `{Resume, Destroy}` directly on 64-bit MSVC, GCC, and Clang while generating a compile-time `fastcall` shim on 32-bit x86 Clang.

Calling `this->handle()` (via `root_work_base::bind_chain(...)`) returns a `std::coroutine_handle<>` addressing the `frame_cb` base subobject. When `.resume()` or `.destroy()` runs on that handle, the bound callback receives `frame_cb*` and recovers `self` via `static_cast` to the enclosing operation state. The `on_resume` path harvests the awaitable result and signals the receiver (synchronous non-tail `await_resume()` plus `set_value` completions use one stack frame per synchronous hop unless queued via an executor); the `on_abandon` path (reached when an uncompleted segment is torn down) destroys the awaitable and completes the receiver with `set_stopped`. The awaitable receives a standard `std::coroutine_handle<>` and treats it identically to any caller coroutine.

## The Flow

Here is what happens, step by step:

- **`as_sender(awaitable)`** stores the awaitable inside a lazy sender.

- **`connect(sender, receiver)`** constructs an immovable operation state (`awaitable_op_state`) that derives from `capy::root_work_base` (inheriting the 16-byte `frame_cb` base and embedding `chain_state` and `await_context`) alongside `std::optional<Aw>` and the receiver inline.

- **`start(op_state)`** begins the operation:

  1. The executor, stop token, and `pmr` allocator (when available) are queried from the receiver's environment, and `this->bind_chain(io_ex, st, fa)` binds `this->handle()` to `chain_` and `env_`.

  2. `await_ready()` is checked. If the awaitable is immediately ready, the result is harvested and the receiver is signaled inline.

  3. Otherwise, `detail::call_await_suspend(&*aw_, h, &this->env_)` passes the `frame_cb` handle `h` (`this->handle()`) and `&env_` into `await_suspend` on the awaitable, driving any returned symmetric-transfer handle through `capy::safe_resume`.

- **The awaitable runs.** It submits work to the reactor - a timer fires, bytes arrive on a socket, a mutex unlocks - parking `h` as a `coro_chain` via `env->park(h)` and posting or dispatching it through the executor on completion.

- **The executor resumes the handle.** Because `h` addresses the `frame_cb` base subobject, `handle.resume()` invokes `root_work_base`'s `Resume` callback with `frame_cb*`. The callback downcasts `frame_cb*` to the operation state via `static_cast`, calls `await_resume()` to harvest the result, and signals the receiver through `set_value`, `set_error`, or `set_stopped`.

The awaitable runs through its entire lifecycle - ready check, suspension, reactor submission, executor resumption, result harvest - directly inside the sender's immovable operation state.

## What This Means

The awaitable ecosystem and the sender ecosystem are no longer
separate worlds. They are one world.

Every ContextAwaitable anyone has written becomes a sender with a single
function call. Awaitable authors gain a new consumer base without
modifying a single line of their code. Sender authors gain access to
every I/O primitive the awaitable ecosystem has produced - and will
produce - at zero allocation cost.

- **One I/O implementation.** The library implements each operation
  once as a ContextAwaitable. Coroutines `co_await` it. Sender pipelines
  consume it through `as_sender`. Both go through the same reactor,
  the same executor, the same platform code.

- **Zero allocation.** The 16-byte `frame_cb` base subobject lives inline inside the immovable operation state. Earlier bridges allocated a separate coroutine frame per I/O operation just to obtain a `coroutine_handle<>`; deriving the operation state from `root_work_base` eliminates that allocation completely.

- **Full protocol fidelity.** The bridge respects `await_ready` for synchronous fast-paths. It normalizes `await_suspend` return types (`void`, `bool`, `coroutine_handle<>`). It propagates the executor and stop token through `await_context`. It routes results to `set_value`, errors to `set_error`, and cancellation to `set_stopped`.

- **Transparent to the awaitable.** The awaitable sees a `coroutine_handle<>` and an `await_context const*`. That handle is the uniform abstraction boundary across both compiler-lowered coroutine frames and `frame_cb`-derived operation states.

- **Works today.** This is shipping code that compiles and passes tests on MSVC, GCC, and Clang, building on the coroutine frame prefix ABI documented in [P3203R0](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2024/p3203r0.html) and packaged behind the opaque `frame_cb` base class in [P4126R2](https://isocpp.org/files/papers/P4126R2.pdf).

## Example

```cpp
namespace capy = boost::capy;
namespace ex = beman::execution;

// A Capy ContextAwaitable - a single-slot waker wait
capy::async_waker waker;
auto sndr = capy::as_sender(waker.wait());

// Connect a receiver whose environment provides a Capy executor
auto op = ex::connect(
    std::move(sndr),
    my_receiver{
        {pool.get_executor(), stop_source.get_token()},
        &done});

// Start the operation inline on op
ex::start(op);

// A user thread wakes the waiter
waker.wake();
```

The receiver's environment provides the executor and stop token. The bridge threads them into the `await_context` that the awaitable expects. When `waker.wake()` runs, the executor resumes the handle and the receiver gets `set_value()`. Sixteen bytes of `frame_cb` base on a 64-bit operation state, stored inline. That is the entire continuation cost.

Welcome to the awaitable universe. Both worlds now run as one.
