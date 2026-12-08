# Unified Work Execution and Coroutine Chain Ownership in Capy and Corosio

- **Author:** Vinnie Falco
- **Date:** 2026-12-07
- **Repositories:** [cppalliance/capy](https://github.com/cppalliance/capy), [cppalliance/corosio](https://github.com/cppalliance/corosio)
- **Target branch:** `develop`

## Executive Summary

When an execution context such as `thread_pool` or an I/O reactor (`io_context`) shuts down with work still queued, two things must happen cleanly:

1. **Suspended C++20 coroutine stacks (`root -> a -> b -> c`) must unwind from their root** so local RAII destructors run in reverse construction order (`c`, then `b`, then `a`) and coroutine frames return to their allocators. In C++20 coroutines, frame ownership points downward (`root -> a -> b -> c`) while executor queues and synchronization wait lists hold the suspended leaf at the bottom (`c`). Calling `.destroy()` on a leaf handle frees `c` alone while stranding `a` and `b` or setting up a double-free when a parent frame later unwinds.
2. **All execution queues must interleave posted coroutine chains, native reactor operations, P2300 sender `schedule` operation states, and non-coroutine callbacks in a single FIFO order** using inline RAII queue links and uniform cleanup.

This document specifies a unified architecture split cleanly across three execution headers:

- **`include/boost/capy/ex/work.hpp`** (`work_node`, `work_item`, `work_queue`) - the intrusive queue and executor layer with a C++17 minimum language floor, which includes solely `detail/config.hpp` and `<utility>`. `work_node` (`24B` on 64-bit) is a standalone three-pointer standard-layout struct (`resume`, `destroy`, `next`) taking `work_node*` with the ordinary C++ calling convention, so C++17-or-later builds of callback codebases such as Bloomberg BDE ([P4435R0](https://isocpp.org/files/papers/P4435R0.pdf); see `test/cxx17/` and `example/bde/`) compile directly against it while coroutine continuation types ([P4126R2](https://isocpp.org/files/papers/P4126R2.pdf)) stay in C++20 translation units. Concrete executors cross between C++17 and C++20 translation units freely; type-erased `executor_ref` and `any_executor` wrappers constructed in a C++17 translation unit (even if later rewrapped in C++20) support `post()`, `context()`, work tracking, equality, and `target<Ex>()` from C++20, whereas `dispatch()` requires a concrete executor or a wrapper chain whose every `executor_ref` and `any_executor` layer was constructed with C++20 coroutines enabled (see `test/cxx17/`).
- **`include/boost/capy/ex/frame_cb.hpp`** (`frame_cb`, `frame_cb_target`) - the C++20 opaque, immovable synthetic coroutine continuation base (`16B` on 64-bit), which includes solely `detail/config.hpp` and `<coroutine>`. It binds `Resume` and `Destroy` at compile time via `frame_cb_target<Resume, Destroy>` so `frame_cb` stores `{Resume, Destroy}` directly on 64-bit MSVC, GCC, and Clang while encapsulating a `fastcall` trampoline on 32-bit x86 Clang, and exposes `handle() noexcept`. Used solely by non-coroutine roots (`run_async_op` and `root_work_base`).
- **`include/boost/capy/ex/coro_chain.hpp`** (`safe_resume`, `coro_chain`, `chain_state`) - the C++20 coroutine-chain specialization built directly on `ex/work.hpp`.

Queue execution and synthetic coroutine continuations sit on separate bases ([P4126R2](https://isocpp.org/files/papers/P4126R2.pdf)). Every object submitted to an executor or placed in a `work_queue` (`chain_state`, reactor operations, `strand_impl::invoker_node`, P2300 `schedule` operation states, and callbacks) derives from **`capy::work_node`** (`24B` on 64-bit). Meanwhile **`capy::frame_cb`** (`16B` on 64-bit) sits solely on non-coroutine roots (`detail::run_async_op` and `capy::root_work_base`) that manufacture a `std::coroutine_handle<>` via `handle()`.

At the handle layer, **`capy::coro_chain`** inherits publicly from **`capy::work_item`** (both `8B`, owning `work_node*` / `chain_state*`). Because `Executor::post` takes `work_item&&`, a `coro_chain&&` binds directly to `post(work_item&&)` with zero wrapper overhead, zero temporary materialization, and automatic preservation of the strong exception guarantee if `post` throws. Meanwhile `Executor::dispatch(coro_chain&&) -> std::coroutine_handle<>` remains coroutine-specific for C++20 symmetric transfer. A single intrusive RAII queue, **`capy::work_queue`**, serves `thread_pool`, `strand`, `capy::test::blocking_context`, `when_all`/`when_any`, and Corosio's I/O reactors alike.

---

## Naming, Headers, and Inheritance Taxonomy

Every public type follows a clean three-header split: **`work` (`ex/work.hpp`) is the C++17 coroutine-agnostic intrusive queue and executor layer; `frame_cb` (`ex/frame_cb.hpp`) is the C++20 opaque synthetic coroutine continuation base (`P4126R2`); and `chain` (`ex/coro_chain.hpp`) is the C++20 coroutine-chain specialization built on `work`.**

| Role | `ex/work.hpp` (C++17) | `ex/frame_cb.hpp` (C++20) | `ex/coro_chain.hpp` & `ex/root_promise_base.hpp` (C++20) |
| - | - | - | - |
| **Intrusive Queue Node** | `capy::work_node` (`24B` on 64-bit; `{ resume, destroy, next }`, standard-layout) | - | `capy::chain_state : work_node` (`72B` on 64-bit; adds `leaf_`, `root_`, `ex_`, `alloc_`, `unwinding_`, `parked_`) |
| **8-Byte Move-Only RAII Handle** | `capy::work_item` (owns `work_node*`) | - | `capy::coro_chain : work_item` (owns `chain_state*`) |
| **16-Byte Intrusive RAII FIFO Queue** | `capy::work_queue` (links `work_node*`, pops `work_item`) | - | *(Uses `work_queue` directly)* |
| **Synthetic Coroutine Continuation** (`16B`) | - | `capy::frame_cb`, `capy::frame_cb_target<Resume, Destroy>` (`cb.handle()`) | Inherited by `detail::run_async_op` (`ex/run_async.hpp`) and `capy::root_work_base<Derived>` |
| **Root Segment Base & Helpers** | - | *(Private base of `root_work_base`)* | `capy::safe_resume`, `capy::root_work_base<Derived>`, `capy::root_promise_base<Derived>` |

### Detailed Role of Each Type

1. **`capy::work_node` (`24B` on 64-bit, `ex/work.hpp`):**
   - Standalone three-pointer standard-layout struct containing `void (*resume)(work_node*) = nullptr;`, `void (*destroy)(work_node*) = nullptr;`, and `work_node* next = nullptr;`.
   - Uses ordinary C++ function pointers taking `work_node*` with the default C++ calling convention (`ex/work.hpp` includes solely `detail/config.hpp` and `<utility>`).
   - Serves as the universal intrusive base class for `capy::work_item` and `capy::work_queue`. Any type deriving from `work_node` can be posted to any Capy `Executor` via `ex.post(work_item{node})`, letting precompiled C++17-or-later translation units (such as a C++17 build of Bloomberg BDE, `P4435R0`; see `test/cxx17/` and `example/bde/`) submit work while coroutine continuation types (`P4126R2`) stay in C++20 translation units.
2. **`capy::work_item` (`8B`, `ex/work.hpp`):**
   - Move-only RAII handle owning a `work_node*`.
   - Calling `w.resume()` or `w()` requires a non-empty `work_item` (asserted via `BOOST_CAPY_ASSERT(node_)` in debug builds), consumes ownership, and calls `node_->resume(node_)`.
   - Destroying a non-empty `work_item` or calling `w.reset()` consumes ownership and calls `node_->destroy(node_)`.
   - Provides `w.target()` to inspect the underlying `work_node*` (for example, comparing against a static sentinel node such as `task_op_`) and `w.release()` to relinquish RAII ownership and return the raw `work_node*`.
   - Serves as the universal parameter type of `Executor::post(work_item&&)`.
3. **`capy::work_queue` (`16B`, `ex/work.hpp`):**
   - Intrusive FIFO queue of `work_item`s linked through `work_node::next`.
   - Accepts `q.push(work_item&&)` (including `coro_chain&&` directly via inheritance) and `q.push(work_node*)` in a single ordered queue.
   - Used by `thread_pool`, `strand` (via `strand_queue`), `capy::test::blocking_context`, `when_all`/`when_any`, and Corosio's I/O schedulers.
   - Destroying a non-empty `work_queue` pops and resets every remaining `work_item`.
   - Single-threaded container: distinct `work_queue` instances are safe to use concurrently, and shared instances rely on external synchronization supplied by the caller (such as the mutex in `thread_pool`, `strand_impl`, or Corosio's schedulers, or single-thread confinement in private queues).
4. **`capy::frame_cb` and `capy::frame_cb_target<Resume, Destroy>` (`16B` on 64-bit, `ex/frame_cb.hpp`):**
   - C++20 opaque, immovable synthetic coroutine continuation base (`P4126R2`); `ex/frame_cb.hpp` includes solely `detail/config.hpp` and `<coroutine>`.
   - Binds non-null `void (*Resume)(frame_cb*)` and `void (*Destroy)(frame_cb*) noexcept` callbacks at compile time via `frame_cb_target<Resume, Destroy>` (`explicit constexpr frame_cb(frame_cb_target<Resume, Destroy>) noexcept`), enforcing at compile time via `Destroy`'s `noexcept` signature and a `requires` constraint (using `<nullptr>` template specializations inside `detail` for GCC `-fsanitize=undefined` compatibility) that `Destroy` is non-throwing and both `Resume` and `Destroy` are non-null.
   - `~frame_cb()` is `protected` and trivial (`= default`), preventing accidental `delete` through `frame_cb*` while keeping derived operation states trivially destructible and `constinit`-capable.
   - Stores `{Resume, Destroy}` directly as two private pointers on 64-bit MSVC, GCC, and Clang, while encapsulating a compile-time `fastcall` `abi_thunk` in code space on 32-bit x86 Clang.
   - Exposes `[[nodiscard]] std::coroutine_handle<> handle() noexcept`, with an inline-assembly provenance barrier on Clang so alias analysis treats the address as a valid coroutine frame. Per `P4126R2` handle identity and lifetime rules, the returned handle supports the full untyped `std::coroutine_handle<>` interface (`bool(h)` is `true`, `h.done()` is `false`, `h != std::noop_coroutine()`, `h.address()` stays stable until invalidated, and `std::coroutine_handle<>::from_address(h.address()) == h`), whereas typed `std::coroutine_handle<Promise>` operations (`promise()`, `from_promise()`, and `std::coroutine_handle<Promise>::from_address`) apply exclusively to compiler-emitted coroutine frames. Calling `.resume()` or `.destroy()` invokes `Resume(this)` or `Destroy(this)`, and either callback may end the lifetime of the derived object before returning; sequential `h.resume()` remains valid while `*this` stays alive even after a throwing `Resume`, whereas `h.destroy()` or a self-destroying `Resume` invalidates `h` and `this->handle()`.
   - Outbound stack-frame limit (`P4126R2`): `Resume` and `Destroy` return `void`, so calling non-tail continuations or `safe_resume` synchronously adds a stack frame per hop unless broken by an executor `post()`.
   - Inherited solely by non-coroutine roots (`detail::run_async_op` and `capy::root_work_base`).
   - **Why `from_handle` is omitted (`P4126R2` Open Design Trade-off 2):** `P4126R2` discusses `std::frame_cb::from_handle(h)` returning `nullptr` for compiler-lowered coroutine frames. Checked discrimination against arbitrary compiler-emitted coroutine frames requires compiler or runtime support, and in library C++20 code every `Resume` and `Destroy` callback already receives `frame_cb*` directly, so `capy::frame_cb` omits `from_handle`.
5. **`capy::chain_state : work_node` (`72B` on 64-bit, `ex/coro_chain.hpp`):**
   - Derives from `work_node` and lives once inside the root of a coroutine segment (`run_async_op`, cross-executor `run`, `when_all` / `when_any` branch runners, `root_promise_base`, `root_work_base`, and Corosio's `timeout_coro`).
   - Stores `leaf_`, `root_`, `ex_`, `alloc_`, `unwinding_`, and `parked_`.
   - Initializes `work_node` with `{&do_resume, &do_destroy, nullptr}` where `do_resume(work_node*)` restores the thread-local frame allocator and tail-resumes `leaf_`, and `do_destroy(work_node*) noexcept` calls `abandon()` to unwind the chain from `root_`.
6. **`capy::coro_chain : public work_item` (`8B`, `ex/coro_chain.hpp`):**
   - Move-only RAII handle owning a suspended `chain_state*` returned by `await_context::park(h)`.
   - Inherits its storage (`work_node* node_`) and RAII teardown (`~work_item()`) directly from `work_item`, so `coro_chain&&` binds directly to `Executor::post(work_item&&)` and `work_queue::push(work_item&&)` with zero wrapper or temporary cost.
   - Provides coroutine-specific operations: `dispatch()`, `release_handle()`, `handle()`, `post()`, `release_address()`, and `from_address(void*)`, alongside `capy::safe_resume(std::coroutine_handle<>) noexcept`.
7. **`capy::root_promise_base<Derived>` and `capy::root_work_base<Derived>` (`ex/root_promise_base.hpp`):**
   - `root_promise_base<Derived>` is the CRTP mixin for custom **coroutine** root promises.
   - `root_work_base<Derived>` is the CRTP base class (deriving privately from `frame_cb`, constructed with `frame_cb_target<&do_resume, &do_destroy>{}`, and embedding `chain_state` + `await_context`) for custom **non-coroutine** roots such as P2300 sender `operation_state`s and callback bridges. Its `bind_chain(...)` obtains the synthetic root handle via `this->handle()`.

```mermaid
classDiagram
    class frame_cb {
        -resume_
        -destroy_
        +handle()
    }
    class root_work_base {
        #chain_
        #env_
        +bind_chain()
    }
    class run_async_op {
        +env_
        +chain_
    }
    class work_node {
        +resume
        +destroy
        +next
    }
    class chain_state {
        -leaf_
        -root_
        -ex_
        -alloc_
        -unwinding_
        -parked_
        +resume()
        +abandon()
    }
    class scheduler_op {
        #func_
        +operator()()
        +destroy()
    }
    class callback_work {
        +mr_
        +fn_
    }
    class work_item {
        #node_
        +resume()
        +reset()
        +target()
        +release()
    }
    class coro_chain {
        +post()
        +dispatch()
        +handle()
    }
    class work_queue {
        -head_
        -tail_
        +push()
        +pop()
    }

    frame_cb <|-- root_work_base
    frame_cb <|-- run_async_op
    root_work_base *-- chain_state
    run_async_op *-- chain_state
    work_node <|-- chain_state
    work_node <|-- scheduler_op
    work_node <|-- callback_work
    work_item <|-- coro_chain
    work_item --> work_node : owns
    work_queue o-- work_node : links
```

---

## Public API in Capy

### `include/boost/capy/ex/work.hpp` (C++17)

```cpp
namespace boost::capy {

struct work_node
{
    void (*resume)(work_node*) = nullptr;
    void (*destroy)(work_node*) = nullptr;
    work_node* next = nullptr;
};

class [[nodiscard]] work_item
{
protected:
    work_node* node_ = nullptr;

    friend class work_queue;

public:
    work_item() = default;
    explicit work_item(work_node* node) noexcept;

    work_item(work_item&& other) noexcept;
    work_item& operator=(work_item&& other) noexcept;
    ~work_item();

    work_item(work_item const&) = delete;
    work_item& operator=(work_item const&) = delete;

    explicit operator bool() const noexcept;
    void reset() noexcept;
    void resume();
    void operator()();
    work_node* target() const noexcept;
    [[nodiscard]] work_node* release() noexcept;
};

class work_queue
{
    work_node* head_ = nullptr;
    work_node* tail_ = nullptr;

public:
    work_queue() = default;
    work_queue(work_queue&& other) noexcept;
    work_queue& operator=(work_queue&& other) noexcept;
    ~work_queue();

    work_queue(work_queue const&) = delete;
    work_queue& operator=(work_queue const&) = delete;

    bool empty() const noexcept;
    void push(work_item&& w) noexcept;
    void push(work_node* node) noexcept;
    void push_front(work_item&& w) noexcept;
    work_item pop() noexcept;
    void splice(work_queue&& other) noexcept;
    void splice(work_queue& other) noexcept;
    void clear() noexcept;
};

} // namespace boost::capy
```

### `include/boost/capy/ex/frame_cb.hpp` (C++20)

```cpp
namespace boost::capy {

class frame_cb;

template<void (*Resume)(frame_cb*), void (*Destroy)(frame_cb*) noexcept>
    requires (/* Resume and Destroy are non-null */)
struct frame_cb_target {};

class frame_cb
{
    // implementation-defined private two-pointer prefix
    // (with compile-time fastcall abi_thunk on 32-bit x86 Clang)

protected:
    ~frame_cb() = default;

public:
    template<void (*Resume)(frame_cb*), void (*Destroy)(frame_cb*) noexcept>
    explicit constexpr frame_cb(
        frame_cb_target<Resume, Destroy> target) noexcept;

    frame_cb(frame_cb const&) = delete;
    frame_cb& operator=(frame_cb const&) = delete;

    // Synthetic untyped handle: supports operator bool, address(),
    // coroutine_handle<>::from_address(), done() (false), resume(), and destroy().
    // Typed coroutine_handle<Promise> operations require a compiler coroutine frame.
    [[nodiscard]] std::coroutine_handle<> handle() noexcept;
};

} // namespace boost::capy
```

### `include/boost/capy/ex/coro_chain.hpp` (C++20 coroutines)

```cpp
namespace boost::capy {

// Resume a raw coroutine handle while preserving thread-local frame allocator.
void safe_resume(std::coroutine_handle<> h) noexcept;

class [[nodiscard]] coro_chain : public work_item
{
    friend class chain_state;

    explicit coro_chain(chain_state* state) noexcept;
    chain_state* state() const noexcept;

public:
    coro_chain() = default;
    coro_chain(coro_chain&& other) noexcept;
    coro_chain& operator=(coro_chain&& other) noexcept;
    ~coro_chain() = default;

    coro_chain(coro_chain const&) = delete;
    coro_chain& operator=(coro_chain const&) = delete;

    void resume();
    void operator()();
    void post();
    [[nodiscard]] std::coroutine_handle<> dispatch();
    [[nodiscard]] std::coroutine_handle<> release_handle() noexcept;
    [[nodiscard]] std::coroutine_handle<> handle() const noexcept;

    [[nodiscard]] void* release_address() noexcept;
    static coro_chain from_address(void* addr) noexcept;
};

class chain_state : public work_node
{
public:
    chain_state() noexcept;
    chain_state(chain_state const&) = delete;
    chain_state& operator=(chain_state const&) = delete;

    void bind(
        std::coroutine_handle<> root,
        executor_ref ex,
        std::pmr::memory_resource* alloc = nullptr) noexcept;

    [[nodiscard]] coro_chain bind_and_park(
        std::coroutine_handle<> root,
        std::coroutine_handle<> leaf,
        executor_ref ex,
        std::pmr::memory_resource* alloc = nullptr) noexcept;

    void bind_root(
        std::coroutine_handle<> self,
        std::pmr::memory_resource* alloc = nullptr) noexcept;

    void set_leaf(
        std::coroutine_handle<> leaf,
        std::pmr::memory_resource* alloc = nullptr) noexcept;

    std::coroutine_handle<> handle() const noexcept;
    executor_ref executor() const noexcept;
    bool abandoned() const noexcept;
    void arm_root() noexcept;
    std::coroutine_handle<> consume_leaf() noexcept;
    void resume();
    void post(coro_chain&& c);
    [[nodiscard]] std::coroutine_handle<> dispatch(coro_chain&& c);
    void abandon() noexcept;
};

} // namespace boost::capy
```

### Executor Concept (`include/boost/capy/concept/executor.hpp`)

```cpp
template<class E>
concept Executor =
    std::is_nothrow_copy_constructible_v<E> &&
    std::is_nothrow_move_constructible_v<E> &&
    requires(E const& ce, E const& ce2, coro_chain c, work_item w) {
        { ce == ce2 } noexcept -> std::convertible_to<bool>;
        { ce.context() } noexcept;
        requires std::is_lvalue_reference_v<decltype(ce.context())> &&
            std::derived_from<
                std::remove_reference_t<decltype(ce.context())>,
                execution_context>;
        { ce.on_work_started() } noexcept;
        { ce.on_work_finished() } noexcept;

        { ce.dispatch(std::move(c)) } -> std::same_as<std::coroutine_handle<>>;
        { ce.post(std::move(w)) };
    };
```

Because `coro_chain` inherits publicly from `work_item`, `ce.post(std::move(c))` binds `coro_chain&&` directly to `work_item&&` with no conversion temporary and no extra instructions.

---

## Design Priorities

Every architectural tradeoff in this document is evaluated against five priorities, in strict order:

1. **Performance** - preserve direct symmetric transfer, compact coroutine frames, steady-state execution with intrusive queue links and reused coroutine frame blocks once a recycling frame allocator is warm, and a minimal cache footprint on the hot path.
2. **User ergonomics** - let application developers write straightforward coroutines and use `thread_pool` or I/O contexts naturally, whether shutting down via `stop_token` and `join()` or stopping a context and letting its destructor clean up.
3. **Fairly resistant to misuse** - make common mistakes fail at compile time or clean up safely through RAII rather than silently corrupting memory or leaking frames.
4. **Pushes the complexity to the implementor of the reactor/event loop** - concentrate subtle concurrency and shutdown rules inside the handful of event loops and reactors (`thread_pool`, `strand_service`, and Corosio's platform backends), which already demand expert systems engineering.
5. **Minimizes burden on the framework authors** - keep life straightforward for the many library authors who write custom coroutine task types (`ContextRunnable`), custom awaitable types (`ContextAwaitable`), sender bridges, and callback adapters.

---

## Part I: Coroutine Chain Ownership

### 1. Why C++20 Coroutine Teardown Is Hard

In callback-based networking libraries, state moves forward by value from one completion handler into the next. At any moment, a single leaf operation sitting inside the reactor or scheduler queue owns the entire operation's state. When `io_context::shutdown()` runs, destroying that single queued handler frees everything in one step.

Separately compiled C++20 coroutines split ownership and resumption into two opposite directions. Consider a coroutine chain `root -> a -> b -> c` suspended on a socket read or an executor queue at leaf `c`:

- **Ownership points downward (`root -> a -> b -> c`).** `root` owns `a`'s coroutine handle, `a`'s suspended frame holds the live `detail::context_awaiter` temporary that owns `b`'s `task`, and `b`'s suspended frame holds the live `detail::context_awaiter` temporary that owns `c`'s `task`.
- **Resumption points upward (`c -> b -> a -> root`).** The executor queue, strand, or I/O operation at the bottom holds leaf handle `c`. Meanwhile `c`'s promise holds a raw continuation handle pointing to `b`, `b`'s promise points to `a`, and `a`'s promise points to `root`.

If a shutting-down queue calls `c.destroy()` directly on the leaf handle it holds, three things go wrong:

1. `c` is freed while `b`, `a`, and `root` remain suspended on the heap forever, leaking their frames and skipping the destructors of every local RAII variable inside `b` and `a`.
2. If anything later destroys `root` or `b`, `b`'s `~task()` calls `c.destroy()` a second time on a dangling handle, causing a double-free.
3. `c`'s local destructors run on whichever thread tore down the queue rather than on the coroutine chain's bound executor.

By contrast, initiating `.destroy()` at `root` on the chain's executor unwinds the stack in the exact right order (`c`, then `b`, then `a`). Inside a suspended C++20 coroutine frame, `.destroy()` destroys live automatic objects in reverse order of construction. Because `a`'s local variables were constructed before `a` evaluated `co_await b()`, `a`'s `context_awaiter` temporary for `b` is destroyed first, entering `b.destroy()`, which enters `c.destroy()` before touching `b`'s locals. Leaf `c` destroys its locals and frees its frame first, followed by `b`, and finally `a` (verified by `testTeardownDestroysInnermostFirst` in `test/unit/task.cpp`). Because each parent frame's destructor calls `.destroy()` on its awaited child handle as an ordinary function call, teardown recurses once per suspended coroutine level and requires chain nesting depth to fit within the thread's call stack.

### 2. Field Survey: How Other C++20 Coroutine Libraries Handle Teardown

A survey of fourteen C++20 coroutine libraries and production frameworks shows that the ecosystem falls into six distinct approaches to tearing down a suspended chain `root -> a -> b -> c`:

- **Structured Drain and `KeepAlive` (`folly::coro`, `Seastar`, `userver`, `yalantinglibs/coro_io`):** Executors run every submitted continuation to completion before shutting down; destroying a `folly::coro::AsyncScope` before `joinAsync()` completes calls `CHECK` and aborts, and `Seastar` requires awaiting `gate::close()` before reactor stop.
- **Mandatory Three-Channel Completion (`std::execution` [P2300R10](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2024/p2300r10.html) / [P3552R3](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2025/p3552r3.html), `stdexec`, `libunifex`):** Every started operation completes via `set_value`, `set_error`, or `set_stopped`; destroying an active `counting_scope` ([P3149R11](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2025/p3149r11.html)) or a `run_loop` with queued work calls `std::terminate()`.
- **Centralized Stack Ownership (`Boost.Asio` `awaitable_thread`):** Moves ownership of `bottom_of_stack_` into the queued `awaitable_async_op_handler` so `~io_context()` unwinds automatically, trading C++20 symmetric transfer for a `pump()` loop inside a closed `awaitable<T, Executor>` type family.
- **Inverted Leaf-Upward `unique_handle` (`Boost.Cobalt`):** Leaf `.destroy()` chains upward through `~task_promise()` resetting `awaited_from`, preserving symmetric transfer on linear `task` chains while requiring dedicated lifetime handling at `fork`, eager `promise`, and raw-handle awaitable edges ([`#180`](https://github.com/boostorg/cobalt/issues/180), [`#198`](https://github.com/boostorg/cobalt/issues/198), [`#221`](https://github.com/boostorg/cobalt/issues/221), [`#224`](https://github.com/boostorg/cobalt/issues/224)).
- **Inline Resumption with Exception (`concurrencpp`):** `~await_via_functor()` sets an interrupted flag and resumes the leaf synchronously on the thread calling `shutdown()` so `await_resume()` throws `errors::broken_task`.
- **Caller-Owned Top-Down `destroy()` (`Cap'n Proto / KJ`) vs. Raw-Handle Queueing (`cppcoro`, `libcoro`, `TooManyCooks`, `async_simple`):** `kj::Promise` cascades `.destroy()` top-down across single-threaded `OwnPromiseNode` trees, whereas executors that queue raw `std::coroutine_handle<>` values leave suspended frames allocated if stopped with work still queued.

| Library | Repository | Version / Ref Surveyed | Primary Teardown Source |
| - | - | - | - |
| `folly::coro` | [`meta/folly`](https://github.com/meta/folly) | `v2026.12.07.00` | [`folly/coro/AsyncScope.h`](https://github.com/meta/folly/blob/v2026.12.07.00/folly/coro/AsyncScope.h) |
| `Seastar` | [`scylladb/seastar`](https://github.com/scylladb/seastar) | `seastar-25.05.0` | [`include/seastar/core/gate.hh`](https://github.com/scylladb/seastar/blob/seastar-25.05.0/include/seastar/core/gate.hh) |
| `userver` | [`userver-framework/userver`](https://github.com/userver-framework/userver) | `v3.3` | [`core/include/userver/engine/task/task_base.hpp`](https://github.com/userver-framework/userver/blob/v3.3/core/include/userver/engine/task/task_base.hpp) |
| `yalantinglibs` (`coro_io`) | [`alibaba/yalantinglibs`](https://github.com/alibaba/yalantinglibs) | `0.6.1` | [`include/ylt/coro_io/io_context_pool.hpp`](https://github.com/alibaba/yalantinglibs/blob/0.6.1/include/ylt/coro_io/io_context_pool.hpp) |
| `stdexec` | [`NVIDIA/stdexec`](https://github.com/NVIDIA/stdexec) | `v0.11.0` | [`include/exec/task.hpp`](https://github.com/NVIDIA/stdexec/blob/v0.11.0/include/exec/task.hpp), [`__run_loop.hpp`](https://github.com/NVIDIA/stdexec/blob/v0.11.0/include/stdexec/__detail/__run_loop.hpp) |
| `libunifex` | [`facebookexperimental/libunifex`](https://github.com/facebookexperimental/libunifex) | `v0.4.0` | [`include/unifex/task.hpp`](https://github.com/facebookexperimental/libunifex/blob/v0.4.0/include/unifex/task.hpp), [`manual_event_loop.hpp`](https://github.com/facebookexperimental/libunifex/blob/v0.4.0/include/unifex/manual_event_loop.hpp) |
| `Boost.Asio` | [`boostorg/asio`](https://github.com/boostorg/asio) | `boost-1.92.0` | [`include/boost/asio/impl/awaitable.hpp`](https://github.com/boostorg/asio/blob/boost-1.92.0/include/boost/asio/impl/awaitable.hpp) |
| `Boost.Cobalt` | [`boostorg/cobalt`](https://github.com/boostorg/cobalt) | `boost-1.92.0` | [`include/boost/cobalt/detail/task.hpp`](https://github.com/boostorg/cobalt/blob/boost-1.92.0/include/boost/cobalt/detail/task.hpp) |
| `concurrencpp` | [`David-Haim/concurrencpp`](https://github.com/David-Haim/concurrencpp) | `v.0.1.7` | [`include/concurrencpp/results/impl/consumer_context.h`](https://github.com/David-Haim/concurrencpp/blob/v.0.1.7/include/concurrencpp/results/impl/consumer_context.h) |
| `Cap'n Proto / KJ` | [`capnproto/capnproto`](https://github.com/capnproto/capnproto) | `v1.6.0` | [`c++/src/kj/async-inl.h`](https://github.com/capnproto/capnproto/blob/v1.6.0/c%2B%2B/src/kj/async-inl.h) |
| `cppcoro` | [`lewissbaker/cppcoro`](https://github.com/lewissbaker/cppcoro) | `master` (`3912152`) | [`lib/static_thread_pool.cpp`](https://github.com/lewissbaker/cppcoro/blob/3912152/lib/static_thread_pool.cpp) |
| `libcoro` | [`jbaldwin/libcoro`](https://github.com/jbaldwin/libcoro) | `v0.17.0` | [`include/coro/thread_pool.hpp`](https://github.com/jbaldwin/libcoro/blob/v0.17.0/include/coro/thread_pool.hpp) |
| `TooManyCooks` | [`tzcnt/TooManyCooks`](https://github.com/tzcnt/TooManyCooks) | `v1.6.1` | [`include/tmc/ex_cpu.hpp`](https://github.com/tzcnt/TooManyCooks/blob/v1.6.1/include/tmc/ex_cpu.hpp) |
| `async_simple` | [`alibaba/async_simple`](https://github.com/alibaba/async_simple) | `1.4` | [`async_simple/coro/Lazy.h`](https://github.com/alibaba/async_simple/blob/1.4/async_simple/coro/Lazy.h) |

Capy's `work_item` + `coro_chain` design combines symmetric transfer, open `ContextAwaitable` concepts, 8-byte `task<T>` and queue handles, intrusive queue links with steady-state coroutine frame reuse once a recycling frame allocator has cached blocks, and automatic RAII teardown when an execution context shuts down with queued work.

---

## Part II: Unified Work Execution (`ex/work.hpp`)

### 3. One Queue for Coroutines, Reactor Ops, Senders, and Callbacks

Every intrusive execution queue in Capy and Corosio is built on `capy::work_queue` storing `capy::work_item` nodes linked via `work_node::next`:

- `thread_pool`, `capy::test::blocking_context`, `when_all`/`when_any` (stack-local launcher queue), `reactor_scheduler` (epoll/kqueue/select), and `uring_scheduler` store queued work directly in `capy::work_queue`.
- `strand_impl` stores a fast-path `std::atomic<work_node*> first_` slot backed by `strand_queue pending_` (a thin wrapper around `capy::work_queue`).
- `win_scheduler` uses `capy::work_queue` (`fast_ops_`) for the lockless tier, the IOCP completion port (`key_continuation` carrying `capy::work_node*`) in `safe` mode, and `op_queue` (`completed_ops_`) for deferred fallbacks.

There is no pointer-tagging and no separate handle abstraction:

- **`capy::chain_state : public work_node`** installs `chain_state::do_resume` (restores TLS frame allocator and tail-resumes `leaf_`) and `chain_state::do_destroy` (calls `abandon()`).
- **`corosio::detail::scheduler_op : public capy::work_node`** installs `do_work_resume` (`(*op)()`) and `do_work_destroy` (`op->destroy()`). Corosio ops (`coro_op`, `signal_op`, and `timer`'s `waiter_node` with its embedded `completion_op`) own the awaiting coroutine's `coro_chain` (`cont` / `cont_`) and reset it on teardown (`destroy_awaiting()` / `destroy()`).
- **`strand_impl`** embeds an `invoker_node` (deriving from `work_node`) and uses intrusive reference counting (`std::atomic<std::size_t> refs_`, `strand_impl_add_ref` / `strand_impl_release`), posting `work_item{&impl.invoker_}` to the inner executor with zero heap allocation and no coroutine invoker or frame cache.
- **Non-coroutine callbacks and P2300 `schedule` operation states** derive from `work_node` and submit directly via `ex.post(work_item{node})`.

Dequeuing and executing in any worker loop or reactor is three lines:

```cpp
capy::work_item item = queue_.pop();
if (item.target() == &task_op_) // optional sentinel check in reactors
    std::ignore = item.release();
else if (item)
    item.resume(); // unconditionally invokes node_->resume(node_)
```

`work_item::resume()` releases ownership before invoking `node_->resume(node_)`, so a throwing `resume` hook disposes of its own node (as `callback_work::do_resume` does via its scope guard) and lets the exception propagate to the enclosing event loop. Caller-driven loops (`capy::test::blocking_context::run()` and Corosio's `io_context::run()`) unwind their per-iteration RAII guards and propagate that exception to the caller of `run()`. Worker threads inside `capy::thread_pool` call `w.resume()` directly on the `std::thread` entry stack, so an exception escaping a custom `work_node::resume` calls `std::terminate()` (coroutine chains capture body exceptions inside `promise_type::unhandled_exception()`).

Draining during shutdown is equally uniform:

```cpp
while (auto item = queue_.pop())
    item.reset(); // unconditionally invokes node_->destroy(node_)
```

If any `capy::work_queue` goes out of scope with items still in it, `~work_queue()` automatically pops and resets every item.

---

## Part III: Bridging Non-Coroutine Code - Callbacks, P2300 Senders, and Boost.Asio

Separating `ex/work.hpp` (C++17 coroutine-agnostic queues), `ex/frame_cb.hpp` (C++20 opaque synthetic coroutine continuations), and `ex/coro_chain.hpp` (C++20 coroutine chains), while unifying `Executor::post` on `work_item&&`, gives non-coroutine code first-class, direct interoperability in every direction while keeping coroutine execution lean.

### 4. Callback-Driven Codebases (Bloomberg BDE as a Worked Example)

Callback-driven codebases - such as game-engine job systems, GUI event loops, RPC frameworks, and arena-allocated service libraries - pair `std::pmr::memory_resource`-style arenas with callback executors. Bloomberg's Basic Development Environment (`BDE`) and `ntf-core` illustrate this pattern at scale with `bslma::Allocator` arenas and callback executors (`bdlmt::ThreadPool`, `bmqex::Executor`, `ntci::Receiver`). In `example/bde/`, `bde_legacy_tu.hpp` and `bde_legacy_tu.cpp` compile strictly as C++17 against `ex/work.hpp` and `ex/executor_ref.hpp`, and `demo_1_cxx17_work_queue.cpp` through `demo_4_sender_coexistence.cpp` exercise real `BloombergLP::bslma::Allocator*` arenas and `bdlmt::ThreadPool` interoperability (the snippets below show the general pattern with `std::pmr::memory_resource*`).

#### Direction A: Posting Intrusive Ops or Arena-Allocated Callbacks to Any Capy Executor

Intrusive operation states derive directly from `capy::work_node` (`24B`, zero allocation) and call `ex.post(capy::work_item{op})`.

Ad-hoc callables allocate a `callback_work<F> : capy::work_node` from a `std::pmr::memory_resource*` (such as a `bslma` arena or `get_recycling_memory_resource()`) and post it to any Capy `Executor` (including `executor_ref`, `any_executor`, `thread_pool`, `strand`, and Corosio `io_context`):

```cpp
template<class F>
struct callback_work final : capy::work_node
{
    std::pmr::memory_resource* mr_;
    F fn_;

    callback_work(std::pmr::memory_resource* mr, F&& fn)
        : capy::work_node{&do_resume, &do_destroy, nullptr}
        , mr_(mr)
        , fn_(std::forward<F>(fn))
    {
    }

    static void do_resume(capy::work_node* p)
    {
        auto* self = static_cast<callback_work*>(p);
        struct guard
        {
            callback_work* ptr;
            ~guard()
            {
                std::pmr::polymorphic_allocator<callback_work>(
                    ptr->mr_).delete_object(ptr);
            }
        } g{self};
        F local(std::move(self->fn_));
        local();
    }

    static void do_destroy(capy::work_node* p) noexcept
    {
        auto* self = static_cast<callback_work*>(p);
        auto* mr = self->mr_;
        std::pmr::polymorphic_allocator<callback_work>(mr).delete_object(self);
    }
};
```

- Submitting `ex.post(capy::work_item{node})` queues the callback in FIFO order alongside coroutine chains and I/O ops.
- If executed (`item.resume()`), `do_resume` moves `fn_` onto the stack, frees `callback_work` back to `mr_` even on throw, and invokes `local()`.
- If the context shuts down without running it (`~work_queue()` or `item.reset()`), `do_destroy` destroys `fn_` and frees the node back to `mr_` without invoking the callback.

#### Direction B: Non-Coroutine Callback Code Awaiting Any `ContextAwaitable`

A non-coroutine caller in a C++20 translation unit can start any `ContextAwaitable` (`capy::task<T>` or a Corosio socket/timer operation) and receive completion in a callback directly through a `capy::root_work_base<Derived>` operation state. Because `root_work_base` uses `frame_cb`, `chain_state`, `std::coroutine_handle<>`, and `std::stop_token`, the bridge template itself compiles as C++20 (as in `example/bde/demo_2_callback_bridge.cpp`); C++17 translation units use Direction A directly or invoke a Direction B bridge through a C++17-header function compiled in C++20:

```cpp
template<class Awaitable, class Callback>
struct async_callback_op final
    : capy::root_work_base<async_callback_op<Awaitable, Callback>>
{
    std::pmr::memory_resource* mr_;
    std::optional<Awaitable> aw_;
    Callback cb_;

    void start(capy::executor_ref ex, std::stop_token st = {})
    {
        auto h = this->bind_chain(ex, std::move(st), mr_);
        if (aw_->await_ready())
        {
            on_resume();
            return;
        }
        auto next = capy::detail::call_await_suspend(&*aw_, h, &this->env_);
        // Plain call (non-tail): synchronous completions add one stack
        // frame per hop unless broken by an executor post().
        if (next != std::noop_coroutine())
            capy::safe_resume(next);
    }

    void on_resume()
    {
        if (this->chain_.abandoned())
        {
            on_abandon();
            return;
        }
        struct guard
        {
            async_callback_op* ptr;
            std::pmr::memory_resource* mr;
            void release() noexcept
            {
                if (auto* p = std::exchange(ptr, nullptr))
                {
                    p->aw_.reset();
                    std::pmr::polymorphic_allocator<async_callback_op>(
                        mr).delete_object(p);
                }
            }
            ~guard() { release(); }
        } g{this, mr_};
        Callback cb(std::move(cb_));
        using R = decltype(aw_->await_resume());
        if constexpr (std::is_void_v<R>)
        {
            aw_->await_resume();
            g.release();
            cb();
        }
        else
        {
            auto result = aw_->await_resume();
            g.release();
            cb(std::move(result));
        }
    }

    void on_abandon() noexcept
    {
        auto* mr = mr_;
        aw_.reset(); // unwinds c -> b -> a while chain_ and env_ are still live
        std::pmr::polymorphic_allocator<async_callback_op>(mr).delete_object(this);
    }
};
```

### 5. Interoperating with `std::execution` (P2300) Senders

#### Direction A: `std::execution::schedule` on Any Capy Executor (Inline Operation State)

Because a P2300 `schedule` operation state is immovable and lives at a stable address until completion, it derives directly from `capy::work_node`:

```cpp
template<class Ex, class Receiver>
struct schedule_op final : capy::work_node
{
    Ex ex_;
    Receiver rcvr_;

    schedule_op(Ex ex, Receiver rcvr)
        : capy::work_node{&do_resume, &do_destroy, nullptr}
        , ex_(std::move(ex))
        , rcvr_(std::move(rcvr))
    {
    }

    static void do_resume(capy::work_node* p) noexcept
    {
        auto* self = static_cast<schedule_op*>(p);
        std::execution::set_value(std::move(self->rcvr_));
    }

    static void do_destroy(capy::work_node* p) noexcept
    {
        auto* self = static_cast<schedule_op*>(p);
        std::execution::set_stopped(std::move(self->rcvr_));
    }

    void start() noexcept
    {
        capy::work_item w{this};
        try
        {
            ex_.post(std::move(w));
        }
        catch(...)
        {
            std::ignore = w.release();
            std::execution::set_error(
                std::move(rcvr_), std::current_exception());
        }
    }
};
```

- `schedule_op` embeds its queue link inline via `work_node` and lives entirely inside the storage where the caller of `connect()` places the operation state (demonstrated in `example/bde/demo_4_sender_coexistence.cpp` and Corosio's `example/execution/corosio_exec.hpp`).
- If the executor shuts down before running `schedule_op`, `~work_item()` invokes `do_destroy`, calling `set_stopped` and satisfying `[exec.async.ops]`.
- Works uniformly for `thread_pool`, `strand`, `executor_ref`, `any_executor`, and Corosio `io_context`.

#### Direction B: Consuming Any `ContextAwaitable` in a Sender Pipeline (`as_sender`)

`awaitable_op_state<Aw, Receiver>` derives from `capy::root_work_base<awaitable_op_state<Aw, Receiver>>` (`example/awaitable-sender/awaitable_sender_detail.hpp`) and embeds `std::optional<Aw>` and `Receiver` inline with zero heap allocation:

- `start()` extracts the Capy executor (or wraps the receiver's P2300 scheduler), stop token, and `pmr` allocator, calls `this->bind_chain(io_ex, st, fa)` (which obtains the synthetic root handle via `this->handle()` on its `frame_cb` base), and invokes `aw_->await_suspend(h, &this->env_)` via `detail::call_await_suspend`.
- On normal completion, `on_resume()` routes `aw_->await_resume()` to `set_value`, `set_error`, or `set_stopped`.
- On abandonment (`~work_item()` during executor teardown), `on_abandon()` calls `aw_.reset()` (unwinding `c -> b -> a`) and then `set_stopped(std::move(rcvr_))`.

### 6. Bridging Boost.Asio in All Three Directions (`example/asio/`)

1. **Wrapping `asio::io_context` as a Capy `Executor` (`api/capy_streams.cpp`, `api/uni_stream.hpp`):** Because `work_item` is move-only, provides `void operator()()`, and runs `destroy` in `~work_item()`, `post(capy::work_item&& w)` submits directly via `net::post(..., std::move(c))` (checking `if (c) throw;` on catch so a handler that Asio destroyed mid-post is not reported as still held).
2. **Awaiting Asio operations from a Capy coroutine (`use_capy`, `api/use_capy.hpp`):** `await_suspend` moves `env->park(h)` into the Asio completion handler lambda and calls `ex.post(std::move(c))` on completion; if `~io_context()` destroys the handler uninvoked, `~coro_chain()` unwinds the chain automatically.
3. **Calling a Capy `ContextAwaitable` from Asio completion tokens (`uni_stream`, `api/uni_stream.hpp`):** Wraps the caller's associated Asio executor in `asio_executor_wrapper` and launches a `capy::task<>` via `capy::run_async(wrapper)(...)` that awaits `capy::any_stream` and forwards `(ec, n)` to the completion handler. (Zero-trampoline `root_work_base` bridges are demonstrated separately in `example/awaitable-sender/awaitable_sender_detail.hpp` and `example/bde/demo_2_callback_bridge.cpp`.)

---

## Part IV: Detailed Mechanics of the Core Solution

### 7. Root-Resident `chain_state`

Every coroutine segment has a root operation or frame (or `root_work_base` state) that outlives every child task in that segment. Five categories of roots own a `chain_state`:

1. **`run_async` (`include/boost/capy/ex/run_async.hpp`):** Stored in `detail::run_async_op`, a non-coroutine `frame_cb` root operation state (constructed with `frame_cb_target<&do_resume, &do_destroy>{}` and obtaining its root handle via `op->handle()`) allocated before the task using the caller's allocator or `memory_resource*`. Its `do_resume(frame_cb*)` checks `op->chain_.abandoned()` (skipping `invoke_` on unwind), destroys `task_h_`, frees `op`, and calls `on_work_finished()`; `do_destroy(frame_cb*)` destroys `task_h_` and frees `op` directly.
2. **Cross-executor `run(ex)` (`include/boost/capy/ex/run.hpp`):** Stored in `boundary_trampoline::promise_type`. When unwound on `ex` (either via `final_suspend()` observing `chain_.abandoned()` or via `~promise_type()`), it calls `unwind()` to destroy the inner chain on `ex` and then resets its held parent `coro_chain` to unwind the caller chain on `caller_ex`. If `ex`'s execution context shuts down while `caller_ex`'s context is still running, that unwind destroys the awaiting coroutine's suspended frame on `caller_ex`, so the awaiting coroutine observes inner-context teardown through its local RAII destructors (while `run_awaitable_ex` holds tracked work on `caller_ex`, whose context outlives both the inner chain and the caller unwind).
3. **`when_all` and `when_any` branch runners (`include/boost/capy/when_all.hpp`, `when_any.hpp`):** Stored in `when_all_runner::promise_type` and `when_any_results_runner::promise_type`. Phase 1 links newly created branch runners into a stack-local `work_queue` via `work_node::next`, and Phase 2 pops each `work_item` and posts it to the executor with zero extra heap allocation.
4. **Custom root coroutines (`root_promise_base` and `bind_root`):** User-defined root promises (such as `corosio::tcp_server::launch_wrapper::promise_type`) inherit `root_promise_base` and call `bind_chain(...)`; standalone single-frame roots (such as `corosio::detail::timeout_coro::promise_type`) embed `chain_state` and call `bind_root(...)`.
5. **Non-coroutine roots (`root_work_base`, e.g. `awaitable_op_state`, `async_callback_op`, and `sender_bridge_op`):** Non-coroutine operation states inherit `root_work_base<Derived>` (deriving privately from `frame_cb`) and call `bind_chain(...)` to bind `this->handle()` to `chain_` and `env_`.

### 8. Why `await_context const*` Stays Separate

Same-executor environment overrides (`co_await run(sub_token)(b())`, `co_await run(sub_alloc)(b())`, and Corosio's `timeout_awaitable`) construct a child `await_context` inside the caller's frame and transfer directly into the inner operation. A single `chain_state` at the root serves one or more nested `await_context` scopes along the call stack. Keeping `await_context const*` as the read-only parameter to `await_suspend(h, env)` preserves `const` correctness, keeps the two-argument `await_suspend` signature intact, and lets `env->park(h)` produce an armed `coro_chain` pointing to the shared `chain_state`.

### 9. Direct Inheritance: `coro_chain : public work_item` and `post(work_item&&)`

When a coroutine chain runs (`a` awaiting `task` `b`, `b` awaiting `task` `c`), control moves by symmetric transfer and `chain_state` sits untouched. Only when leaf `c` suspends at an executor, strand, synchronization primitive, or I/O operation does the awaiter call `env->park(h)`, recording `leaf_ = h` (and `alloc_ = env->frame_allocator`) and returning an 8-byte `coro_chain`.

Because `coro_chain` derives publicly from `work_item`:

- **Zero-cost binding to `Executor::post(work_item&&)`:** Calling `ex.post(std::move(c))` binds `coro_chain&&` directly to `work_item&&` with no temporary object and no wrapper.
- **Automatic strong exception guarantee:** If `ex.post(std::move(c))` throws before taking ownership of `w`, `c.node_` is untouched and remains armed in the caller.
- **Inline `dispatch(coro_chain&&)`:** Calls `c.release_handle()`, clearing `c.node_` and returning `leaf_` for symmetric transfer.
- **Normal wakeup:** Dequeuing a `work_item` and calling `item.resume()` (or `item()`) clears `node_` and invokes `node_->resume(node_)`. For `chain_state`, `do_resume` restores `alloc_` if needed and tail-resumes `leaf_`.

### 10. Single-Pass Shutdown via `execution_context::is_shutdown()`

Cooperative live cancellation via `std::stop_token` is distinct from chain abandonment: cancelled operations complete normally through `work_item::resume()` (`chain_state::do_resume()`) with `chain_.abandoned() == false`, delivering an error such as `capy::cond::canceled`.

When an armed `coro_chain` or `work_item` holding a `chain_state` is instead destroyed or reset without being resumed, `chain_state::abandon()` runs:

- **Live abandonment (`ex_ && !ex_.context().is_shutdown()` on first `abandon()`):** `abandon()` flips `unwinding_` to `true` via `unwinding_.exchange(true, std::memory_order_acq_rel)`, redirects `leaf_ = root_`, clears `alloc_ = nullptr`, and posts `coro_chain{this}` to `ex_`. When `ex_` runs that item, `chain_state::do_resume()` **resumes** `root_` (it does not call `.destroy()` on `root_`) on its bound executor thread. Each root inspects `chain_.abandoned()` and unwinds its child chain (`c`, then `b`, then `a`) without invoking user completion handlers (or returning `false` / `std::nullopt` in `root_promise_base`, or calling `on_abandon()` in `root_work_base`).
- **Shutdown disposal (`ex_.context().is_shutdown()`, empty `ex_`, or a second `abandon()` with `unwinding_` already `true`):** `abandon()` skips posting and calls `std::exchange(root_, nullptr).destroy()` right in place. Inside the root `promise_type::~promise_type()` (or `run_async_op::do_destroy()`, or `root_work_base::do_destroy()`), the child task handle is destroyed before member destructors, unwinding `c`, then `b`, then `a` while `chain_state`, `await_context`, and `work_guard` are still live.

During context teardown, `execution_context::shutdown()` sets `shutdown_` atomically (`std::memory_order_acq_rel`) before invoking `p->shutdown()` on services in reverse order of creation, and services join any internal worker threads before returning. If a pre-join service thread checked `!ex_.context().is_shutdown()` just before `shutdown_` became `true` and posted `coro_chain{this}`, that `post()` finishes before the service's `shutdown()` returns, and `thread_pool::drain_abandoned()`, `reactor_scheduler::destroy_queued()`, `uring_scheduler::destroy_queued()`, and `win_scheduler::sweep_port()` drain until the queue is empty (and drain a second time after `destroy()`). Draining those posted unwinds invokes `abandon()` a second time; since `unwinding_` is already `true`, it takes the `else if(root_)` branch and destroys `root_` in place. (External threads must still never call `post()` concurrently with context destruction.)

### 11. Compact 8-Byte `task<T>`

In `task<T>` (`include/boost/capy/task.hpp`) and `context_awaitable_promise_base` (`include/boost/capy/ex/context_awaitable_promise_base.hpp`), `task<T>` tracks whether its frame is currently lent to an awaiting parent (`mark_lent()` in `await_suspend()`, `clear_lent()` in `await_resume()`). When `BOOST_CAPY_TASK_TAGGED_LENT` is `1` (all supported compilers except GCC `< 14`, which hits a `__builtin_coro_done` alias-tracking issue), `task<T>` stores `std::uintptr_t h_` and tags bit 0 to record lent state with zero promise overhead; on GCC `< 14` (`BOOST_CAPY_TASK_TAGGED_LENT == 0`), `context_awaitable_promise_base` stores `bool lent_ = false`.

When `~task()` (or `task::operator=`) destroys a lent frame, `destroy_frame()` delegates to `context_awaitable_promise_base::destroy_coro_lent(h)`, which calls `std::terminate()` in both debug and release builds unless `h.done()` or `p.env_ && p.env_->is_unwinding()`. This catches illegal destruction of any awaited `task<T>` (even before it reaches a child `co_await`) while keeping `sizeof(task<T>) == sizeof(void*)` (`8B`) in all configurations.

---

## Part V: Evaluation Against the Five Priorities

- **Priority 1 (Performance):** Symmetric transfer stays untouched; `sizeof(task<T>) == 8B`; `sizeof(work_item) == sizeof(coro_chain) == 8B`; `sizeof(work_queue) == 16B`; `sizeof(frame_cb) == 16B`; `sizeof(work_node) == 24B` with `std::is_standard_layout_v<work_node> == true`; `sizeof(chain_state) == 72B` on 64-bit. Queue submission uses intrusive `work_node` links across `thread_pool`, `strand` (embedded `invoker_node` with intrusive refcount in `strand_impl`), `when_all`/`when_any`, P2300 `schedule_op`, and Corosio schedulers, while coroutine frames come from the active frame allocator and reuse cached blocks in steady state when backed by `execution_context`'s default recycling memory resource (`thread_pool` configures `std::allocator<void>` by default unless overridden via `set_frame_allocator`, `run_async`, or `run`). Size, layout, and teardown invariants are verified in `test/unit/ex/frame_cb.cpp` (`sizeof(frame_cb)`, `!std::is_destructible_v<frame_cb>`, `constinit` trivial destruction, `requires` target constraints on `frame_cb_target`, `handle()` identity, sequential/throwing `resume()`, and `root_work_base`), `test/unit/ex/coro_chain.cpp` (`sizeof` checks for `work_node`, `coro_chain`, `work_item`, and `work_queue`, plus `std::is_standard_layout_v<work_node>` and `std::is_base_of_v<work_node, chain_state>`), `test/unit/task.cpp` (`sizeof(task<void>)`, `sizeof(task<int>)`, and `testTeardownDestroysInnermostFirst`), and `test/cxx17/work.cpp` (strict C++17 compilation against `ex/work.hpp`).
- **Priority 2 (User Ergonomics):** Plain `task<T>` coroutines with `run_async`, `when_all`, `when_any`, and `run`, supporting both structured `stop_token` + `join()` shutdown and abrupt `~thread_pool()` / `~io_context()` teardown. `work_item` implements `operator()()`, enabling direct submission to Boost.Asio and BDE callable queues.
- **Priority 3 (Resistance to Misuse):** Armed `coro_chain` instances are created through `env->park(h)` (plus `from_address(void*)` for proactor round-trips); `work_item`, `coro_chain`, `work_queue`, and `frame_cb` are `[[nodiscard]]` / move-only or immovable types; zero `detail::` reach-ins.
- **Priority 4 (Complexity in Reactors/Event Loops):** All concurrency and shutdown mechanics live inside `chain_state`, `work_queue`, `thread_pool`, `strand_service`, and Corosio's scheduler backends.
- **Priority 5 (Low Burden on Framework Authors):** Custom tasks inherit `context_awaitable_promise_base`; custom awaitables call `env->park(h)` and `ex.post(...)`; custom operations and P2300 `schedule` ops derive from `capy::work_node` (`ex/work.hpp`, C++17 standard-layout); non-coroutine roots derive from `capy::root_work_base<Derived>` (`ex/root_promise_base.hpp`, backed by `ex/frame_cb.hpp`).
