# Unified Work Execution and Coroutine Chain Ownership in Capy and Corosio

- **Author:** Vinnie Falco
- **Date:** 2026-12-05
- **Repositories:** [cppalliance/capy](https://github.com/cppalliance/capy), [cppalliance/corosio](https://github.com/cppalliance/corosio)
- **Target branch:** `develop`

## Executive Summary

When an execution context such as `thread_pool` or an I/O reactor (`io_context`) shuts down with work still queued, two things must happen cleanly:

1. **Suspended C++20 coroutine stacks (`root -> a -> b -> c`) must unwind from their root** so local RAII destructors run in reverse construction order (`c`, then `b`, then `a`) and coroutine frames return to their allocators. In C++20 coroutines, frame ownership points downward (`root -> a -> b -> c`) while executor queues and synchronization wait lists hold the suspended leaf at the bottom (`c`). Calling `.destroy()` on a leaf handle frees `c` alone while stranding `a` and `b` or setting up a double-free when a parent frame later unwinds.
2. **Mixed ready queues in I/O reactors must interleave posted coroutine chains, native completion operations, and non-coroutine callbacks in a single FIFO order** without heap allocation, pointer-tagging hacks, or manual non-RAII cleanup loops.

Previously, Capy and Corosio solved these two problems with two separate, leaky mechanisms:

- In Capy, `chain_owner`, `continuation`, `abandon()`, and `abandonable<A>` split a single logical fiber of execution across three structs, grew `task<T>` from 8 bytes to 16 bytes, embedded 40 bytes of scheduling state in every leaf awaiter, allocated a `continuation[]` array on the heap in range `when_all` and `when_any`, and forced every executor and primitive to write manual `capy::abandon(c)` loops across two-pass `drain()` shutdowns.
- In Corosio, `detail::ready_queue` stole the low bit of each queued pointer (`ready_cont_bit = 1`) to distinguish a `scheduler_op*` from a `capy::continuation*`, commandeering `continuation::reserved` and `scheduler_op::q_next_` as untyped `void*` links in a non-RAII container that leaked its contents unless manually drained.

This document specifies a unified architecture built on a single inheritance hierarchy and a clear naming convention:

- **`chain` (`chain_state`, `coro_chain`, `chain_queue`, `root_promise_base`)** refers specifically to a suspended C++20 coroutine chain and pure coroutine-chain containers.
- **`work` (`frame_cb`, `work_node`, `work_item`, `work_queue`, `root_work_base`)** refers to the general intrusive execution hierarchy and mixed RAII containers that hold coroutine chains, native I/O operations (`scheduler_op`), and non-coroutine callbacks or sender operation states.

At the base of the inheritance hierarchy is **`capy::frame_cb`** (`16B`), whose two function pointers (`resume` and `destroy`) match the C++20 coroutine frame prefix used by MSVC, GCC, and Clang so `cb.handle()` produces a valid `std::coroutine_handle<>`. Deriving from `frame_cb` is **`capy::work_node`** (`24B`), which adds `work_node* next = nullptr;`. Whoever wants to put an object into a `work_queue` derives their object from `work_node`. Because `capy::chain_state` (`64B`), Corosio's `detail::scheduler_op`, and arena-allocated callback wrappers all derive from `work_node`, coroutine chains, native reactor operations, and callbacks mix seamlessly in `capy::work_queue` in strict FIFO order with zero tag bits, and clean themselves up automatically via RAII when any handle or queue is destroyed.

---

## Naming and Inheritance Taxonomy: What Is What

Every public type in this design follows a strict division: **`work` is the general intrusive execution layer (coroutines, native I/O ops, callbacks, and senders); `chain` is the coroutine-chain specialization derived from `work`.**

| Role | **`work`** (General: Coroutines + Ops + Callbacks + Senders) | **`chain`** (Coroutine Chains Specifically) |
| - | - | - |
| **Synthetic Coroutine Prefix** (`16B`) | **`capy::frame_cb`** (`{ resume, destroy, handle() }`) | *(Inherited via `work_node`)* |
| **Intrusive Queue Node Base** (`24B` / `64B`) | **`capy::work_node : frame_cb`** (adds `work_node* next`) | **`capy::chain_state : work_node`** (adds `leaf_`, `root_`, `ex_`, `alloc_`, `unwinding_`) |
| **8-Byte Move-Only RAII Handle** | **`capy::work_item`** (owns `work_node*`; implicitly converts from `coro_chain&&`) | **`capy::coro_chain`** (owns `chain_state*`) |
| **16-Byte Intrusive RAII FIFO Queue** | **`capy::work_queue`** (links `work_node*`, pops `work_item`) | **`capy::chain_queue`** (links `chain_state*`, pops `coro_chain`) |
| **Root Segment Mixin** | **`capy::root_work_base<Derived>`** (non-coroutine root for Senders and Callbacks) | **`capy::root_promise_base<Derived>`** (coroutine `promise_type` root) |

### Detailed Role of Each Type

1. **`capy::frame_cb` (`16B`, public struct):**
   - Contains `void (*resume)(frame_cb*) = nullptr;` and `void (*destroy)(frame_cb*) = nullptr;`.
   - Matches the two-pointer coroutine frame prefix on MSVC, GCC, and Clang so `cb.handle()` returns `std::coroutine_handle<>::from_address(this)`.
   - Used anywhere a non-coroutine object needs to act as a `std::coroutine_handle<>` (including direct tail-call symmetric transfer from `await_suspend`).
2. **`capy::work_node : frame_cb` (`24B`, public struct):**
   - Adds `work_node* next = nullptr;` to `frame_cb`.
   - The universal intrusive base class for `capy::work_queue`. Any type that derives from `work_node` can be held by `work_item`, queued in `work_queue`, and converted to a `std::coroutine_handle<>` via `handle()`.
3. **`capy::chain_state : work_node` (`64B`, public class):**
   - Derives from `work_node` and lives once inside the root of a coroutine segment (`run_async`, cross-executor `run`, `when_all` / `when_any` branch runners, `strand_invoker`, `root_promise_base`, and `root_work_base`).
   - Stores `leaf_`, `root_`, `ex_`, `alloc_`, and `unwinding_`.
   - Initializes `work_node::resume` to `chain_state::do_resume` (which restores the thread-local frame allocator and resumes `leaf_`) and `work_node::destroy` to `chain_state::do_destroy` (which calls `abandon()` to unwind the chain from `root_`).
4. **`capy::coro_chain` (`8B`, public move-only RAII class):**
   - Owns a suspended `chain_state*` returned by `await_context::park(h)` and passed to `Executor::post(coro_chain&&)` / `dispatch(coro_chain&&)`.
   - Calling `c.resume()` or `c()` calls `state_->resume()` directly inline (zero indirect call overhead on pure coroutine paths).
   - Destroying a non-empty `coro_chain` or calling `c.reset()` calls `state_->abandon()`, unwinding `c -> b -> a` from the root.
5. **`capy::chain_queue` (`16B`, public move-only RAII class):**
   - Intrusive FIFO queue of `coro_chain` handles linked through `chain_state::next`.
   - Used by pure coroutine executors and primitives (`thread_pool`, `strand`, `async_mutex`, `async_event`).
   - Destroying a non-empty `chain_queue` pops and unwinds every remaining `coro_chain`.
6. **`capy::work_item` (`8B`, public move-only RAII class):**
   - Owns a `work_node*`. Implicitly constructs from `coro_chain&&` (upcasting `chain_state*` to `work_node*`) or explicitly from `work_node*`.
   - Calling `w.resume()` or `w()` consumes ownership and calls `node_->resume(node_)`.
   - Destroying a non-empty `work_item` or calling `w.reset()` consumes ownership and calls `node_->destroy(node_)`.
   - Provides `w.target()` to inspect the underlying `work_node*` (for example, checking `w.target() == &task_op_`) and `w.release()` to disarm a static sentinel node without invoking `destroy`.
7. **`capy::work_queue` (`16B`, public move-only RAII class):**
   - Intrusive FIFO queue of `work_item`s linked through `work_node::next`.
   - Accepts `q.push(work_item&&)`, `q.push(coro_chain&&)`, and `q.push(work_node*)` in a single ordered queue with zero pointer-tagging.
   - Destroying a non-empty `work_queue` pops and resets every remaining `work_item`.
8. **`capy::root_promise_base<Derived>` and `capy::root_work_base<Derived>`:**
   - `root_promise_base<Derived>` is the CRTP mixin for custom **coroutine** root promises.
   - `root_work_base<Derived>` is the CRTP base class (deriving from `frame_cb` and embedding `chain_state` + `await_context`) for custom **non-coroutine** roots such as P2300 sender `operation_state`s and callback bridges.

```mermaid
classDiagram
    class frame_cb {
        +resume_fn resume
        +destroy_fn destroy
        +handle() coroutine_handle
    }
    class work_node {
        +work_node* next
    }
    class chain_state {
        -coroutine_handle leaf_
        -coroutine_handle root_
        -executor_ref ex_
        -memory_resource* alloc_
        -atomic_bool unwinding_
        +resume()
        +abandon()
    }
    class scheduler_op {
        +func_type func_
        +operator()()
        +destroy()
    }
    class callback_work {
        +F fn_
        +memory_resource* mr_
    }
    class coro_chain {
        -chain_state* state_
        +resume()
        +reset()
    }
    class work_item {
        -work_node* node_
        +resume()
        +reset()
        +target() work_node*
    }
    class chain_queue {
        -chain_state* head_
        -chain_state* tail_
        +push(coro_chain)
        +pop() coro_chain
    }
    class work_queue {
        -work_node* head_
        -work_node* tail_
        +push(coro_chain)
        +push(work_item)
        +push(work_node*)
        +pop() work_item
    }

    frame_cb <|-- work_node
    work_node <|-- chain_state
    work_node <|-- scheduler_op
    work_node <|-- callback_work
    coro_chain --> chain_state : owns
    work_item --> work_node : owns
    coro_chain ..> work_item : upcasts
    chain_queue o-- chain_state : links via next
    work_queue o-- work_node : links via next
```

---

## Proposed Public API in Capy

```cpp
namespace boost::capy {

struct frame_cb;
struct work_node;
class chain_state;
class coro_chain;
class chain_queue;
class work_item;
class work_queue;
class execution_context;
class executor_ref;

// 16-byte synthetic coroutine frame prefix.
// The two function pointers match the C++20 coroutine frame layout on MSVC,
// GCC, and Clang so handle() produces a std::coroutine_handle<> whose
// .resume() and .destroy() invoke resume(this) and destroy(this).
struct frame_cb
{
    void (*resume)(frame_cb*) = nullptr;
    void (*destroy)(frame_cb*) = nullptr;

    std::coroutine_handle<> handle() noexcept
    {
        return std::coroutine_handle<>::from_address(static_cast<void*>(this));
    }
};

// 24-byte intrusive base node for objects placed into a work_queue.
// Derive custom operations, sentinels, or callback nodes from work_node.
struct work_node : frame_cb
{
    work_node* next = nullptr;
};

// 8-byte move-only RAII handle owning a suspended coroutine chain.
// Resuming consumes ownership; destroying while armed unwinds from the root.
class [[nodiscard]] coro_chain
{
    chain_state* state_ = nullptr;

    friend class chain_state;
    friend class chain_queue;
    friend class work_item;
    friend class work_queue;

    explicit coro_chain(chain_state* state) noexcept;

public:
    coro_chain() = default;
    coro_chain(coro_chain&& other) noexcept;
    coro_chain& operator=(coro_chain&& other) noexcept;
    ~coro_chain();

    coro_chain(coro_chain const&) = delete;
    coro_chain& operator=(coro_chain const&) = delete;

    // True when holding a suspended coroutine chain.
    explicit operator bool() const noexcept;

    // Unwind the held chain now if armed, leaving *this empty.
    void reset() noexcept;

    // Consume ownership, install the chain's frame allocator, and resume the leaf.
    void resume();

    // Callable adapter equivalent to resume(), enabling direct submission to foreign executors.
    void operator()();

    // Post *this to the chain's bound executor, consuming ownership on success.
    void post();

    // Dispatch *this through the chain's bound executor, returning a symmetric-transfer handle.
    std::coroutine_handle<> dispatch();

    // Consume ownership and return the raw leaf handle for inline symmetric transfer.
    std::coroutine_handle<> release_handle() noexcept;

    // Peek at the raw leaf handle without consuming ownership.
    std::coroutine_handle<> handle() const noexcept;

    // Escape hatches for kernel proactors and C void* queues (IOCP, io_uring, PostMessage, GCD).
    void* release_address() noexcept;
    static coro_chain from_address(void* addr) noexcept;
};

// 16-byte intrusive FIFO queue of coro_chain nodes stored in root promises.
// Destroying a non-empty queue pops and unwinds every remaining chain via ~coro_chain().
class chain_queue
{
    chain_state* head_ = nullptr;
    chain_state* tail_ = nullptr;

public:
    chain_queue() = default;
    chain_queue(chain_queue&& other) noexcept;
    chain_queue& operator=(chain_queue&& other) noexcept;
    ~chain_queue();

    chain_queue(chain_queue const&) = delete;
    chain_queue& operator=(chain_queue const&) = delete;

    bool empty() const noexcept;
    void push(coro_chain&& c) noexcept;
    void push_front(coro_chain&& c) noexcept;
    coro_chain pop() noexcept;
    void splice(chain_queue&& other) noexcept;
    void clear() noexcept;
};

// 8-byte move-only RAII handle owning any work_node (a coro_chain, a native
// I/O operation, or a callback node).
// Resuming invokes node_->resume(node_); destroying while armed invokes
// node_->destroy(node_).
class [[nodiscard]] work_item
{
    work_node* node_ = nullptr;

    friend class work_queue;

public:
    work_item() = default;

    // Take ownership of a work_node directly.
    explicit work_item(work_node* node) noexcept;

    // Implicitly convert an owning coro_chain into a work_item.
    work_item(coro_chain&& c) noexcept;

    work_item(work_item&& other) noexcept;
    work_item& operator=(work_item&& other) noexcept;
    ~work_item();

    work_item(work_item const&) = delete;
    work_item& operator=(work_item const&) = delete;

    // True when holding a work node.
    explicit operator bool() const noexcept;

    // Destroy/unwind the held node now if non-empty, leaving *this empty.
    void reset() noexcept;

    // Consume ownership and invoke node_->resume(node_).
    void resume();

    // Callable adapter equivalent to resume().
    void operator()();

    // Peek at the underlying work_node pointer without consuming ownership
    // (for example, to compare against a static sentinel op).
    work_node* target() const noexcept;

    // Release ownership of the underlying work_node pointer without invoking
    // resume or destroy (used when disarming a static sentinel op).
    work_node* release() noexcept;
};

// 16-byte intrusive FIFO queue of work_item nodes (mixing coro_chain and
// custom work_node operations in a single queue with zero tag bits).
// Destroying a non-empty work_queue pops and resets every remaining item.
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
    void push(coro_chain&& c) noexcept;
    void push(work_node* node) noexcept;
    void push_front(work_item&& w) noexcept;
    work_item pop() noexcept;
    void splice(work_queue&& other) noexcept;
    void splice(work_queue& other) noexcept;
    void clear() noexcept;
};

// Shared state for a coroutine chain segment, deriving from work_node.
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

    void bind_root(std::coroutine_handle<> self) noexcept;
    void set_leaf(
        std::coroutine_handle<> leaf,
        std::pmr::memory_resource* alloc = nullptr) noexcept;

    std::coroutine_handle<> handle() const noexcept;
    executor_ref executor() const noexcept;
    bool abandoned() const noexcept;
    void resume();
    void abandon() noexcept;
};

// Immutable environment propagated forward through ContextAwaitable::await_suspend.
struct await_context
{
    executor_ref executor;
    std::stop_token stop_token;
    std::pmr::memory_resource* frame_allocator = nullptr;
    chain_state* chain = nullptr;

    // Record leaf handle h in the root chain state and return an armed RAII coro_chain.
    coro_chain park(std::coroutine_handle<> h) const noexcept;
    bool is_unwinding() const noexcept;
};

// CRTP mixin for custom segment-owning root coroutines.
template<typename Derived>
class root_promise_base
    : public context_awaitable_promise_base<Derived>
{
public:
    void bind_chain(
        std::coroutine_handle<Derived> self,
        executor_ref ex,
        std::stop_token st = {},
        std::pmr::memory_resource* alloc = nullptr) noexcept;

    bool chain_unwound() const noexcept;
    chain_state& state() noexcept;
};

// CRTP base for non-coroutine roots (P2300 sender operation_states and
// callback bridges) that start and await a ContextAwaitable chain.
template<typename Derived>
class root_work_base : private frame_cb
{
protected:
    chain_state chain_;
    await_context env_;

public:
    root_work_base() noexcept;

    // Bind this non-coroutine root's synthetic handle to chain_ and env_.
    std::coroutine_handle<> bind_chain(
        executor_ref ex,
        std::stop_token st = {},
        std::pmr::memory_resource* alloc = nullptr) noexcept;
};

} // namespace boost::capy
```

### Removed Public Symbols

- `boost::capy::continuation` (`include/boost/capy/continuation.hpp`) - replaced by `boost::capy::coro_chain` and `boost::capy::work_item`.
- `boost::capy::chain_owner` (`include/boost/capy/ex/abandon.hpp`) - replaced by `boost::capy::chain_state`, `boost::capy::root_promise_base`, and `boost::capy::root_work_base`.
- `boost::capy::abandon(continuation&)` (`include/boost/capy/ex/abandon.hpp`) - replaced by `coro_chain::~coro_chain()`, `coro_chain::reset()`, `work_item::~work_item()`, and `work_item::reset()`.
- `boost::capy::abandonable<A>` (`include/boost/capy/ex/abandon.hpp`) - replaced by `root_promise_base::chain_unwound()`.
- `boost::corosio::detail::ready_queue`, `ready_is_continuation`, `ready_as_op`, `ready_as_cont` (`corosio/include/boost/corosio/detail/ready_queue.hpp`) - replaced by `boost::capy::work_queue` and `boost::capy::work_item`.

---

## Design Priorities

Every architectural tradeoff in this document is evaluated against five priorities, in strict order:

1. **Performance** - preserve zero-overhead symmetric transfer, compact coroutine frames, zero steady-state heap allocations, and minimal cache footprint on the hot path.
2. **User ergonomics** - let application developers write straightforward coroutines and use `thread_pool` or I/O contexts naturally, whether shutting down via `stop_token` and `join()` or stopping a context and letting its destructor clean up.
3. **Fairly resistant to misuse** - make common mistakes fail at compile time or clean up safely through RAII rather than silently corrupting memory or leaking frames.
4. **Pushes the complexity to the implementor of the reactor/event loop** - concentrate subtle concurrency and shutdown rules inside the handful of event loops and reactors (`thread_pool`, `strand_service`, and Corosio's platform backends), which already demand expert systems engineering.
5. **Minimizes burden on the framework authors** - keep life straightforward for the many library authors who write custom coroutine task types (`ContextRunnable`), custom awaitable types (`ContextAwaitable`), sender bridges, and callback adapters.

---

## Part I: Coroutine Chain Ownership (`chain`)

### 1. Why C++20 Coroutine Teardown Is Hard

In callback-based Boost.Asio, state moves forward by value from one completion handler into the next. At any moment, a single leaf operation sitting inside the reactor or scheduler queue owns the entire operation's state. When `io_context::shutdown()` runs, destroying that single queued handler frees everything in one step.

Separately compiled C++20 coroutines split ownership and resumption into two opposite directions. Consider a coroutine chain `root -> a -> b -> c` suspended on a socket read or an executor queue at leaf `c`:

- **Ownership points downward (`root -> a -> b -> c`).** `root` owns `a`'s coroutine handle, `a`'s suspended frame holds the live `detail::context_awaiter` temporary that owns `b`'s `task`, and `b`'s suspended frame holds the live `detail::context_awaiter` temporary that owns `c`'s `task`.
- **Resumption points upward (`c -> b -> a -> root`).** The executor queue, strand, or I/O operation at the bottom holds leaf handle `c`. Meanwhile `c`'s promise holds a raw continuation handle pointing to `b`, `b`'s promise points to `a`, and `a`'s promise points to `root`.

If a shutting-down queue calls `c.destroy()` directly on the leaf handle it holds, three things go wrong:

1. `c` is freed while `b`, `a`, and `root` remain suspended on the heap forever, leaking their frames and skipping the destructors of every local RAII variable inside `b` and `a`.
2. If anything later destroys `root` or `b`, `b`'s `~task()` calls `c.destroy()` a second time on a dangling handle, causing a double-free.
3. `c`'s local destructors run on whichever thread tore down the queue rather than on the coroutine chain's bound executor.

By contrast, initiating `.destroy()` at `root` on the chain's executor unwinds the stack in the exact right order (`c`, then `b`, then `a`). Inside a suspended C++20 coroutine frame, `.destroy()` destroys live automatic objects in reverse order of construction. Because `a`'s local variables were constructed before `a` evaluated `co_await b()`, `a`'s `context_awaiter` temporary for `b` is destroyed first, entering `b.destroy()`, which enters `c.destroy()` before touching `b`'s locals. Leaf `c` destroys its locals and frees its frame first, followed by `b`, and finally `a` (verified by `testTeardownDestroysInnermostFirst` in `test/unit/task.cpp`). The whole problem is getting from the parked leaf `c` back to `root` cleanly and automatically.

### 2. Problems with the Previous `continuation` + `abandon()` Design

1. **One logical chain was fractured across three structs.** At any instant, a linear coroutine segment has one root frame, at most one suspended leaf coroutine, one executor affinity, and at most one queue residency. Previously Capy split that single identity across `await_context` (40 bytes in the root), `chain_owner` (48 bytes in the root, duplicating `continuation` and `executor_ref`), and `continuation` (24 bytes in every leaf awaiter, plus a 16-byte `executor_ref` copy in primitives such as `async_mutex::lock_awaiter` and `async_event::wait_awaiter`).
2. **Manual `capy::abandon(c)` pushed teardown burden onto every implementor.** Because `continuation` was a trivially copyable aggregate with a trivial destructor, any container or primitive holding parked coroutines had to write explicit destructor and shutdown loops calling `capy::abandon(c)`.
3. **Unconditional re-posting during shutdown forced two-pass `drain()` ceremony.** When `execution_context::shutdown()` shut down services such as `strand_service`, `chain_owner::abandon()` unconditionally called `ex_.post(self_)` back into the context that was already shutting down. Consequently, every execution context had to keep accepting `post` after `shutdown()`, run `shutdown()`, call `drain()`, call `destroy()`, and call `drain()` a second time.
4. **Silent memory corruption if a custom awaitable forgets `owner`.** Writing `continuation{h}` instead of `continuation{h, nullptr, env->owner}` compiled cleanly and passed happy-path tests, then destroyed only the leaf frame on shutdown.
5. **Trivial copyability and `post(continuation&)` invited address-stability bugs.** `Executor::post(continuation&)` linked `&c` intrusively via `c.reserved` and required `c` to stay at a stable address until dequeued, yet `continuation` was trivially copyable and movable.
6. **Hot-path size bloat and extra heap allocation in range combinators.**
   - `sizeof(task<T>)` doubled from 8 bytes to 16 bytes due to `bool lent_` on the outer `task` struct.
   - Leaf awaiters in `async_mutex`, `async_event`, `async_waker`, and `test::stream` stored 40 bytes of scheduling fields (`continuation cont_` plus `executor_ref ex_`), and Corosio's `bytes_op_base`, `value_op_base`, and `void_op_base` each embedded a 24-byte `mutable capy::continuation cont_;`.
   - `when_all_homogeneous_state` and `when_any` heap-allocated `std::make_unique<continuation[]>(count)` (`runner_handles_`) just to post initial branch runners.

### 3. Field Survey: How Other C++20 Coroutine Libraries Handle Teardown

A survey of thirteen C++20 coroutine libraries and production frameworks shows that the ecosystem falls into six distinct approaches to tearing down a suspended chain `root -> a -> b -> c`.

#### Method 1: Structured Drain and `KeepAlive` (Forbid Unresumed Drop)

Used by [`folly::coro`](https://github.com/facebook/folly/tree/main/folly/coro), [`Seastar`](https://github.com/scylladb/seastar), [`userver`](https://github.com/userver-framework/userver), and [`yalantinglibs/coro_io`](https://github.com/alibaba/yalantinglibs).

- **Mechanism:** Executors are contractually required to execute every submitted continuation before shutting down. In `folly::coro`, `BasePromise` holds a pointer-sized `Executor::KeepAlive<>` (passing zero-atomic `.get_alias()` tokens down nested `co_await` expressions), and `ThreadPoolExecutor::stop()` as well as `EventBase::~EventBase()` block until all outstanding `KeepAlive` tokens drop to zero. Dynamic tasks run inside `folly::coro::AsyncScope` or `CancellableAsyncScope`, whose destructor calls `CHECK` (aborting in both debug and release builds) if `co_await scope.joinAsync()` was skipped.
- **Tradeoffs:** Keeps `task` and executor queues lean and works naturally with symmetric transfer and completion-based kernel I/O (`io_uring` and IOCP). In exchange, application code must always cancel and await an explicit scope or gate before destroying an execution context; stopping an event loop early and letting its destructor clean up parked tasks is forbidden.

#### Method 2: Mandatory Three-Channel Completion and `unhandled_stopped()`

Used by C++26 `std::execution` ([P2300R10](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2024/p2300r10.html)), `std::execution::task` ([P3552R3](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2025/p3552r3.html) and [`bemanproject/task`](https://github.com/bemanproject/task)), [`NVIDIA/stdexec`](https://github.com/NVIDIA/stdexec), and [`libunifex`](https://github.com/facebookexperimental/libunifex).

- **Mechanism:** `[exec.async.ops]` requires every started operation to complete through `set_value`, `set_error`, or `set_stopped`. Destroying an in-flight `operation_state` has undefined behavior (`[exec.opstate.general]`), and destroying an unjoined `counting_scope` ([P3149R11](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2025/p3149r11.html)) or a non-empty `run_loop` invokes `std::terminate()`. When leaf `c` cancels, it calls `set_stopped()` on `b`'s receiver, which calls `b.promise().unhandled_stopped()` instead of `b.resume()`, symmetrically transferring straight up the chain (`c -> b -> a -> root`).
- **Tradeoffs:** Exception-free $O(\text{depth})$ cancellation unwind and inline child operation states, paired with heavy awaiter and operation-state footprints (exceeding 100 bytes per non-inline `co_await` when P3552 `affine` wraps a `task_scheduler` hop) and mandatory two-phase async shutdown.

#### Method 3: Centralized Stack Ownership Inside the Queued Handler

Used by [`Boost.Asio`](https://github.com/boostorg/asio) (`asio::awaitable`, `asio::co_spawn`, and `detail::awaitable_thread`).

- **Mechanism:** `co_spawn` allocates a synthetic entry-point frame (`bottom_of_stack_`), and each `co_await` keeps downward RAII ownership inside the caller's live `awaitable<T, Executor>` temporary (`entry -> a -> b -> c`) while maintaining `caller_` and `top_of_stack_` pointers for execution. When leaf `c` suspends on an async operation or `post`, `c` detaches `bottom_of_stack_` and moves ownership of the entire `awaitable_thread` into the `awaitable_async_op_handler` queued inside `io_context`. During `io_context::shutdown()`, destroying that queued handler runs `~awaitable_thread()`, which calls `unwind_through_executor()` to post a cleanup lambda whose destruction calls `bottom_frame->destroy()`.
- **Tradeoffs:** Gives users clean synchronous `~io_context()` teardown on a single context with an 8-to-16-byte handler and shared root state. The cost is giving up C++20 symmetric transfer in favor of a `pump()` loop on every `co_await` and return, inhibiting compiler HALO optimizations, and locking coroutines into a closed `awaitable<T, Executor>` world.

#### Method 4: Inverted Leaf-Upward `unique_handle` Ownership

Used by [`Boost.Cobalt`](https://github.com/boostorg/cobalt) (`cobalt::task`, `cobalt::promise`, and `cobalt::use_op`).

- **Mechanism:** Cobalt wraps the suspended leaf coroutine handle inside `cobalt::unique_handle<void>` inside `cobalt::completion_handler`. When `a` awaits `b`, `b`'s receiver takes ownership of `a` via `awaited_from` (`unique_handle<void>`). On `io_context::shutdown()`, destroying `completion_handler` destroys leaf `c`, whose `~task_promise()` resets `receiver->awaited_from` to destroy `b`, chaining upward (`c -> b -> a`) in place.
- **Tradeoffs:** Preserves symmetric transfer across linear `task` chains while supporting `io_context::shutdown()`, yet turns fragile at fork, eager-coroutine, and foreign-awaitable boundaries ([boostorg/cobalt#180](https://github.com/boostorg/cobalt/issues/180), [boostorg/cobalt#198](https://github.com/boostorg/cobalt/issues/198), [boostorg/cobalt#221](https://github.com/boostorg/cobalt/issues/221), [boostorg/cobalt#224](https://github.com/boostorg/cobalt/issues/224)).

#### Method 5: Inline Resumption with an Interruption Exception

Used by [`concurrencpp`](https://github.com/David-Haim/concurrencpp) (`details::await_via_functor`).

- **Mechanism:** Built-in `resume_on` and timer awaitables wrap `{ handle, &m_interrupted }` inside a 64-byte SBO `concurrencpp::task`. When `executor::shutdown()` clears its queues on the calling thread, `~await_via_functor()` sets `*m_interrupted = true` and resumes leaf `c` synchronously on the `shutdown()` thread so `c`'s `await_resume()` throws `errors::broken_task`.
- **Tradeoffs:** Violates executor and strand thread affinity during `shutdown()` and requires C++ exceptions on teardown.

#### Method 6: Caller-Owned Top-Down `destroy()` vs. Raw-Handle Drop

- **Caller-owned top-down `destroy()` ([`Cap'n Proto / KJ`](https://github.com/capnproto/capnproto) `kj::Promise<T>`):** Each parent `PromiseAwaiter` uniquely owns its child via `OwnPromiseNode`, while the single-threaded `EventLoop` holds disarmable `Event*` pointers. Dropping the root `Promise` or `kj::TaskSet` synchronously cascades `coroutine.destroy()` top-down (`root -> a -> b -> c`).
- **Raw-handle drop ([`cppcoro`](https://github.com/lewissbaker/cppcoro), [`libcoro`](https://github.com/jbaldwin/libcoro), [`TooManyCooks`](https://github.com/tzcnt/TooManyCooks), and [`alibaba/async_simple`](https://github.com/alibaba/async_simple)):** Executor queues hold raw `std::coroutine_handle<>` values or trivially destructible wrappers. Stopping a context with pending work leaks `root -> a -> b -> c`.

#### Ecosystem Comparison Matrix

| Design | Queue Element | Leaf Awaiter Plumbing | Task-to-Task Call | Open Concepts | Unjoined Context Shutdown | Primary Limitation |
| - | - | - | - | - | - | - |
| **Capy `coro_chain` + `work_queue`** | `8B` RAII `coro_chain` / `work_item` | `0-8B` | Symmetric transfer | Yes (`ContextAwaitable`) | Automatic via `~coro_chain()` / `~work_item()` | Segment state at `when_all`/`run(ex)`; `void*` proactor queues drain via `from_address` |
| **Capy Old (`continuation` + `abandon`)** | `24B` POD `continuation` | `24-40B` | Symmetric transfer | Yes (`ContextAwaitable`) | Manual `capy::abandon(c)` + two-pass `drain()` | Manual `abandon()` everywhere; `16B` `task`; forgotten `owner` corrupts heap |
| **`Boost.Asio` (`awaitable_thread`)** | `8B` RAII `awaitable_thread` | `8-16B` | `pump()` trampoline loop | Closed (`awaitable<T, Ex>`) | Automatic via `~awaitable_thread()` | `pump()` overhead per `co_await`; inhibits HALO; closed type system |
| **`Boost.Cobalt` (`unique_handle`)** | `8B` `unique_handle<void>` | `4096B` SBO buffer | Symmetric transfer | Partial (raw handles leak) | Leaf `.destroy()` chains upward via `~promise` | `fork` parent UAF mid-destroy; eager `promise` order bugs; single-threaded |
| **`folly::coro` / `Seastar`** | `KeepAlive` / `task*` | `8B` alias | Symmetric transfer | Yes | Forbidden (`KeepAlive` blocks; `~AsyncScope` aborts) | Mandatory `AsyncScope` / `gate` drain before context teardown |
| **`std::execution` / `stdexec` (P2300/P3552)** | Immovable `opstate` | `>100B` with `affine` | Symmetric transfer (`stdexec::task`) | Yes (Sender/Receiver) | Forbidden (`~run_loop` / `~counting_scope` `terminate()`) | Mandatory two-phase async shutdown; large operation states |
| **`Cap'n Proto / KJ` (`kj::Promise`)** | Intrusive `Event*` | `8B` `OwnPromiseNode` | Event-loop `arm()` | Closed (`kj::Promise`) | Automatic via `~Promise()` / `~TaskSet()` | Single-threaded readiness I/O; `final_suspend` always suspends |
| **`concurrencpp` (`await_via_functor`)** | `64B` SBO `task` | `16B` | Symmetric transfer | Broken on `task(handle)` | Resumes leaf on `shutdown()` thread and throws | Violates executor thread affinity on shutdown; requires exceptions |
| **`cppcoro` / `libcoro` / `TMC` / `async_simple`** | `8B` raw `coroutine_handle<>` | `8-16B` | Symmetric transfer | Yes | Leaks chain (or deadlocks `syncAwait` / `shutdown`) | Unsafe whenever context stops with queued or racing work |

---

## Part II: Unifying Coroutine Chains and Native Operations (`work` vs `chain`)

### 4. The Tension Between Pure Coroutine Queues and Mixed Reactor Queues

In Capy's pure coroutine facilities (`thread_pool`, `strand`, `async_mutex`, `async_event`, `async_waker`), every queued item is a suspended coroutine chain (`coro_chain`). A `chain_queue` only ever links `chain_state` nodes, and popping from it always yields a `coro_chain`.

In an I/O reactor (`corosio::detail::reactor_scheduler` for epoll, kqueue, and select; `corosio::detail::uring_scheduler` for `io_uring`; `corosio::detail::win_scheduler` for Windows IOCP), the scheduler's ready queue (`completed_ops_` and `private_queue`) must interleave **two** kinds of work in a single FIFO order:

1. **Posted coroutine chains (`coro_chain`)** - submitted via `io_context::executor_type::post(coro_chain&&)` (for example from `run_async`, `strand`, `async_event::set()`, `async_mutex::unlock()`, or an immediately expired `timer`).
2. **Native scheduler operations (`scheduler_op*`)** - internal reactor state machines and I/O completion envelopes:
   - `task_op_` (the circulating sentinel that tells worker threads to poll `epoll_wait`, `kevent`, `select`, or `io_uring_enter` once per round of ready work so reposting coroutines never starve I/O).
   - `reactor_descriptor_state` (queued when the kernel reports readiness so a worker thread runs `perform_io()` under the descriptor's mutex).
   - `coro_op` subclasses (`reactor_op`, `uring_op`, `overlapped_op`, `file_op`, `raf_op`, `resolve_op`), `timer::waiter_node::completion_op`, and `signal_op` (which live inside the I/O object's implementation or timer waiter because the kernel holds their address until completion, and which must disarm `stop_cb`, decode raw kernel results into `*ec_out` and `*bytes_out`, and release `object_ref_` before dispatching the awaiting coroutine's `coro_chain`).
   - `signal_drain_op_` and `submit_sqes_op_` (reactor bookkeeping operations with no coroutine attached).

Notice two critical facts about how Corosio works:

- **Every I/O operation in Corosio (`coro_op`, `completion_op`, `signal_op`) already owns the awaiting coroutine's `coro_chain` as a member (`capy::coro_chain cont;`)!** When the I/O operation is drained during shutdown (`op->destroy()`), `coro_op::destroy_awaiting()` simply calls `cont.reset()`, unwinding the coroutine chain from its root. And because `coro_op` holds `coro_chain cont` by value, Corosio's awaitable base classes (`bytes_op_base`, `value_op_base`, `void_op_base`) no longer need `mutable capy::continuation cont_;` at all - saving 24 bytes in every single socket, file, timer, signal, and resolver awaitable!
- **The ready queue (`completed_ops_`) must remain a single FIFO queue** so `task_op_`, completed `scheduler_op`s, and posted `coro_chain`s execute in strict arrival order.

### 5. How `frame_cb`, `work_node`, `work_item`, and `work_queue` Eliminate Pointer Tagging

Why did Corosio's old `ready_queue` have to steal bit 0 of each pointer (`ready_cont_bit = 1`), cast between `uintptr_t` and `void*`, and suppress GCC `-Warray-bounds` warnings?
Only because `capy::continuation` and `corosio::detail::scheduler_op` did not share a common intrusive base class!

With `frame_cb` and `work_node`, inheritance replaces pointer tagging:

```cpp
struct frame_cb
{
    void (*resume)(frame_cb*) = nullptr;
    void (*destroy)(frame_cb*) = nullptr;

    std::coroutine_handle<> handle() noexcept
    {
        return std::coroutine_handle<>::from_address(static_cast<void*>(this));
    }
};

struct work_node : frame_cb
{
    work_node* next = nullptr;
};
```

1. **`frame_cb` (`16B`):** Matches the C++20 coroutine frame prefix on MSVC, GCC, and Clang. `cb.handle()` returns a `std::coroutine_handle<>` whose `.resume()` calls `cb.resume(&cb)` and whose `.destroy()` calls `cb.destroy(&cb)`.
2. **`work_node : frame_cb` (`24B`):** Adds `work_node* next = nullptr;`. Whoever wants to put an object into a `work_queue` derives their object from `capy::work_node`.

Now see how `capy::chain_state` and `corosio::detail::scheduler_op` both derive from `capy::work_node`:

#### A. `capy::chain_state : public work_node`

```cpp
class chain_state : public work_node
{
    friend class ::boost::capy::coro_chain;
    friend class ::boost::capy::chain_queue;

    std::coroutine_handle<> leaf_;
    std::coroutine_handle<> root_;
    executor_ref ex_;
    std::pmr::memory_resource* alloc_ = nullptr;
    std::atomic<bool> unwinding_{false};
#ifndef NDEBUG
    bool parked_ = false;
#endif

    static void do_resume(frame_cb* p)
    {
        static_cast<chain_state*>(p)->resume();
    }

    static void do_destroy(frame_cb* p) noexcept
    {
        static_cast<chain_state*>(p)->abandon();
    }

public:
    chain_state() noexcept
        : work_node{{&do_resume, &do_destroy}, nullptr}
    {
    }
    // ...
};
```

- When `coro_chain::resume()` is called on a `coro_chain` (for example in `thread_pool` or `strand` via `chain_queue`), it calls `state_->resume()` **directly inline** without going through the function pointer.
- When a `coro_chain` is pushed into a mixed `capy::work_queue` (implicitly converting `coro_chain&&` to `work_item`), `work_item::resume()` calls `node_->resume(node_)` (`chain_state::do_resume`), and `work_item::reset()` / `~work_item()` calls `node_->destroy(node_)` (`chain_state::do_destroy` -> `abandon()`).

#### B. `corosio::detail::scheduler_op : public capy::work_node`

In Corosio, `scheduler_op` derives from `capy::work_node` (replacing both `intrusive_queue<scheduler_op>::node` and `void* q_next_`):

```cpp
class scheduler_op : public capy::work_node
{
    static void do_resume(capy::frame_cb* p)
    {
        (*static_cast<scheduler_op*>(p))();
    }

    static void do_destroy(capy::frame_cb* p) noexcept
    {
        static_cast<scheduler_op*>(p)->destroy();
    }

protected:
    scheduler_op() noexcept
        : capy::work_node{{&do_resume, &do_destroy}, nullptr}
        , func_(nullptr)
    {
    }

    explicit scheduler_op(func_type func) noexcept
        : capy::work_node{{&do_resume, &do_destroy}, nullptr}
        , func_(func)
    {
    }
    // ...
};
```

#### C. How `reactor_scheduler` and `uring_scheduler` Use `capy::work_queue`

In `reactor_scheduler` and `uring_scheduler`:

- `completed_ops_`, `private_queue`, and `local_ops` are all `capy::work_queue`.
- Posting a `coro_chain`:
  ```cpp
  completed_ops_.push(std::move(c));
  ```
- Posting a `scheduler_op*`:
  ```cpp
  completed_ops_.push(op);
  ```
- Dequeuing in `do_one()`:
  ```cpp
  capy::work_item item = completed_ops_.pop();
  if (item.target() == &task_op_)
  {
      std::ignore = item.release(); // disarm static sentinel before re-pushing
      // ... poll reactor and push(&task_op_) ...
  }
  if (item)
  {
      // ... unlock mutex ...
      [[maybe_unused]] work_cleanup on_exit{this, &lock, ctx};
      item.resume(); // resumes coro_chain OR calls (*op)()!
      return 1;
  }
  ```
- Draining during shutdown (`destroy_queued`):
  ```cpp
  while (auto item = completed_ops_.pop())
  {
      if (item.target() == &task_op_)
      {
          std::ignore = item.release();
          continue;
      }
      lock.unlock();
      item.reset(); // unwinds coro_chain from root OR calls op->destroy()!
      lock.lock();
  }
  ```
- And if any `capy::work_queue` goes out of scope with items still in it, `~work_queue()` automatically pops and resets every item!

---

## Part III: Bridging Non-Coroutine Code - Callbacks (BDE), Senders (`std::execution`), and Boost.Asio

A major architectural strength of separating `work` (`frame_cb`, `work_node`, `work_item`, `work_queue`, `root_work_base`) from `chain` (`chain_state`, `coro_chain`, `chain_queue`, `root_promise_base`) is that **non-coroutine code gets first-class, zero-trampoline interoperability in every direction without imposing any Sender/Receiver or Asio completion-token cost on coroutine code.**

### 6. Bridging Non-Coroutine Callbacks (e.g., Bloomberg BDE and `ntf-core`)

Large pre-C++20 codebases such as Bloomberg's Basic Development Environment (`BDE`) and `ntf-core` use `std::pmr::memory_resource` / `bslma::Allocator` arenas (`bsl::allocator` inherits from `std::pmr::polymorphic_allocator`) and callback-driven executors (`bdlmt::ThreadPool`, `bmqex::Executor`, `ntci::Receiver`) without turning every RPC stub above them into a C++20 coroutine.

`work_node`, `frame_cb`, and `root_work_base` bridge non-coroutine callback code in both directions:

#### Direction A: Queuing a Dynamically / Arena-Allocated Callback into `work_queue` or `chain_queue`

Any callable `F` allocated from a `std::pmr::memory_resource*` (such as a `bslma` arena or `get_recycling_memory_resource()`) derives from `capy::work_node`:

```cpp
template<class F>
struct callback_work final : capy::work_node
{
    std::pmr::memory_resource* mr_;
    F fn_;

    callback_work(std::pmr::memory_resource* mr, F&& fn)
        : capy::work_node{{&do_resume, &do_destroy}, nullptr}
        , mr_(mr)
        , fn_(std::forward<F>(fn))
    {
    }

    static void do_resume(capy::frame_cb* p)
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

    static void do_destroy(capy::frame_cb* p) noexcept
    {
        auto* self = static_cast<callback_work*>(p);
        auto* mr   = self->mr_;
        std::pmr::polymorphic_allocator<callback_work>(mr).delete_object(self);
    }
};
```

- Pushing `work_item{node}` into `work_queue` queues the callback right alongside `coro_chain`s and `scheduler_op`s in FIFO order.
- If the queue executes it (`item.resume()`), `do_resume` moves the callable onto the stack, invokes `local()`, and frees the `callback_work` node back to `mr_` even if moving or invoking `fn_` throws.
- If the context shuts down without running it (`~work_queue()` or `item.reset()`), `do_destroy` runs `~F()` and frees the node back to `mr_` without invoking the callback.

#### Direction B: Non-Coroutine Callback Code Awaiting Any `ContextAwaitable` (Zero Coroutine Trampoline)

In the reverse direction, a non-coroutine caller in BDE can start any `ContextAwaitable` (such as a `capy::task<T>` or a Corosio socket/timer operation) and receive the completion in a callback **without writing a coroutine or allocating a coroutine trampoline frame**, by deriving a bridge object from `capy::root_work_base`:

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
        if (next != std::noop_coroutine())
            next.resume();
    }

    void on_resume()
    {
        if (this->chain_.abandoned())
        {
            on_abandon();
            return;
        }
        auto* mr = mr_;
        Callback cb(std::move(cb_));
        using R = decltype(aw_->await_resume());
        if constexpr (std::is_void_v<R>)
        {
            aw_->await_resume();
            std::pmr::polymorphic_allocator<async_callback_op>(mr).delete_object(this);
            cb();
        }
        else
        {
            auto result = aw_->await_resume();
            std::pmr::polymorphic_allocator<async_callback_op>(mr).delete_object(this);
            cb(std::move(result));
        }
    }

    void on_abandon() noexcept
    {
        auto* mr = mr_;
        aw_.reset(); // unwinds c -> b -> a while chain_ and env_ are still live!
        std::pmr::polymorphic_allocator<async_callback_op>(mr).delete_object(this);
    }
};
```

Look at what happens here:

1. `this->bind_chain(ex, st, mr_)` returns `h` (`frame_cb::handle()`), which is a synthetic `std::coroutine_handle<>` pointing to the `root_work_base` subobject.
2. `aw_->await_suspend(h, &this->env_)` starts the `ContextAwaitable` directly from normal C++ code.
3. Every child `task` or Corosio I/O operation inside `aw_` sees a standard `std::coroutine_handle<>` (`h`) and `await_context` (`&this->env_`), and allocates its coroutine frames from `mr_` (`bslma::Allocator` / `std::pmr::memory_resource*`).
4. When `aw_` finishes, its `final_suspend` symmetrically transfers to `h`, which tail-calls `on_resume()` to deliver `aw_->await_resume()` to the callback.
5. If the execution context shuts down while `aw_` is suspended three frames deep (`a -> b -> c`), `~coro_chain()` triggers `on_abandon()`, which resets `aw_` (unwinding `c`, then `b`, then `a`) and deallocates the bridge back to `mr_`.

### 7. Consuming Any `ContextAwaitable` in a `std::execution` (P2300) Sender Pipeline

The exact same `root_work_base` mechanism lets a C++26 `std::execution` (P2300) sender pipeline consume any `ContextAwaitable` with **zero heap allocation** (`example/awaitable-sender/awaitable_sender.hpp` and `awaitable_sender_detail.hpp`):

```mermaid
sequenceDiagram
    participant Pipe as Sender Pipeline (then / upon_error / sync_wait)
    participant Op as awaitable_op_state : root_work_base
    participant Aw as ContextAwaitable (task / Corosio I/O)
    participant Ex as Capy Executor or P2300 Scheduler

    Pipe->>Op: ex::connect(as_sender(aw), rcvr)
    Pipe->>Op: ex::start(op)
    Op->>Op: Extract executor, stop_token, pmr allocator from get_env(rcvr)
    Op->>Op: h = bind_chain(io_ex, st, fa)
    Op->>Aw: aw.await_suspend(h, &env_)
    Aw->>Ex: env->park(leaf_h) -> coro_chain
    Ex-->>Aw: Resumes leaf_h (or resets coro_chain on shutdown)
    Aw->>Op: Final suspend transfers to h (frame_cb)
    alt Normal completion
        Op->>Aw: aw.await_resume()
        Op->>Pipe: set_value(rcvr, val) / set_error(rcvr, ec) / set_stopped(rcvr)
    else Chain abandoned (~coro_chain)
        Op->>Aw: aw_.reset() (unwinds c -> b -> a in reverse order)
        Op->>Pipe: set_stopped(rcvr)
    end
```

1. **`as_sender(CtxAw&&)`:** Wraps any `ContextAwaitable` in `awaitable_sender<CtxAw>`, deducing P2300 `completion_signatures` (`set_value_t(...)`, `set_error_t(...)`, `set_stopped_t()`) from `aw.await_resume()`.
2. **`connect(rcvr)` -> `awaitable_op_state<CtxAw, Receiver> : root_work_base<...>`:**
   - Because P2300 `operation_state` is immovable and lives at a stable address until completion, `awaitable_op_state` derives from `capy::root_work_base` (using 100% public Capy types, never touching `detail::`) and embeds `std::optional<CtxAw> aw_` and `Receiver rcvr_` inline.
   - No coroutine frame is allocated for the bridge.
3. **`start()`:**
   - Queries `get_env(rcvr)` for a Capy executor (`get_context_executor`) or wraps the receiver's P2300 scheduler (`get_scheduler`) in a `scheduler_executor`.
   - Bridges the receiver's stop token (`std::stop_token` passthrough or `inplace_stop_token` callback) and `std::pmr::polymorphic_allocator` resource into `this->bind_chain(io_ex, st, fa)`.
   - Starts `aw_` via `call_await_suspend(&*aw_, h, &this->env_)`.
4. **Three-Channel Completion and Abandonment Safety:**
   - On normal completion, `on_resume()` calls `aw_->await_resume()` and routes the result to `set_value`, `set_error`, or `set_stopped`.
   - On abandonment (`~coro_chain()` during executor teardown), `on_abandon()` calls `aw_.reset()` (unwinding `c -> b -> a` in innermost-first order) and then calls `std::execution::set_stopped(std::move(rcvr_))`, satisfying P2300's `[exec.async.ops]` requirement that every started operation state completes on one of the three receiver channels.

### 8. Bridging Boost.Asio in All Three Directions (`example/asio/`)

`coro_chain` and `root_work_base` also simplify all three directions of Boost.Asio interoperability in `example/asio/`:

#### Direction A: Wrapping `asio::io_context` as a Capy `Executor` (`capy_streams.cpp`, `uni_stream.hpp`)

Because `coro_chain` is move-only, provides `void operator()()` (which calls `resume()`), and unwinds the chain in `~coro_chain()`, adapting any Asio executor to `capy::Executor` is a direct `asio::post` call:

```cpp
void post(capy::coro_chain&& c) const
{
    net::post(ioc_->get_executor(), std::move(c));
}
```

- When `ioc.run()` invokes the queued handler, Asio calls `c()`, which restores the thread-local frame allocator and resumes the leaf coroutine.
- When `~io_context()` destroys uninvoked handlers during Asio shutdown, destroying the handler runs `~coro_chain()`, which unwinds `c -> b -> a` automatically. The old `example/asio/api/abandon_guard.hpp` wrapper is deleted completely.

#### Direction B: Awaiting Asio Operations from a Capy Coroutine (`use_capy` in `use_capy.hpp`, `asio_socket` in `capy_streams.cpp`)

When a Capy `task<T>` awaits an Asio async operation (`co_await sock.async_read_some(buf, use_capy)`), `await_suspend` moves `env->park(h)` directly into the Asio completion handler lambda:

```cpp
auto handler = [this, ex = env->executor, c = env->park(h)](
    Args... args) mutable
{
    store_result(std::move(args)...);
    ex.post(std::move(c));
};
```

- On normal completion, `ex.post(std::move(c))` resumes the awaiting Capy coroutine on its bound executor.
- If the Asio `io_context` shuts down and destroys the completion handler without invoking it, `~coro_chain()` inside the lambda destructor unwinds the suspended Capy coroutine chain automatically.

#### Direction C: Calling a Capy `ContextAwaitable` (`any_stream`) from Asio Completion Tokens (`uni_stream.hpp`)

In `example/asio/api/uni_stream.hpp`, `uni_stream` exposes a `capy::any_stream` as an Asio `AsyncReadStream` / `AsyncWriteStream` (`net::async_read(stream, buf, callback)` or `net::use_awaitable`).

Previously, `uni_stream::initiate_async_read_some` had to call `capy::run_async(wrapper)` with an inline `[](...) -> capy::task<>` coroutine lambda - allocating **two** coroutine frames on every read or write! With `capy::root_work_base<Derived>`, `uni_stream` can allocate a single non-coroutine bridge op using Asio's own `net::get_associated_allocator(handler)` (making steady-state reads and writes **zero-allocation** through Asio's thread-local recycling allocator) and drive `stream_.read_some(...)` directly via `bind_chain(...)`, just like `async_callback_op` and `awaitable_op_state`.

---

## Part IV: Detailed Mechanics of the Core Solution

### 9. Root-Resident `chain_state`

Every coroutine run has a base coroutine frame (or `root_work_base` state) that outlives every child task in that segment. Six sites own a `chain_state`:

1. **`run_async` (`include/boost/capy/ex/run_async.hpp`):** Stored in `run_async_trampoline::promise_type`, replacing both `continuation task_cont_` and `chain_owner owner_`.
2. **Cross-executor `run(ex)` (`include/boost/capy/ex/run.hpp`, `run_awaitable_ex`):** Stored in `boundary_trampoline::promise_type`, replacing `chain_owner segment_` and `task_cont_`. When unwound on `ex`, `boundary_trampoline` destroys the inner chain on `ex` and then resets its held parent `coro_chain` to unwind the caller chain on `caller_ex`.
3. **`when_all` and `when_any` branch runners (`include/boost/capy/when_all.hpp` and `include/boost/capy/when_any.hpp`):** Stored in each branch runner's `promise_type`. In homogeneous range overloads, Phase 1 links the newly created branch `chain_state` nodes into a stack-local list via `work_node::next` and Phase 2 posts each `coro_chain` to the executor, eliminating `runner_handles_` and its `std::make_unique<continuation[]>(count)` heap allocation.
4. **`strand_invoker` (`src/ex/detail/strand_service.cpp`):** Stored in `strand_invoker::promise_type` inside `strand_service`'s single-slot cached frame as a 1-frame chain (`root_ == leaf_`). While a user's `coro_chain` waits inside `strand_impl::pending_`, `strand_invoker`'s own `coro_chain` is posted to the inner executor, keeping the two queue links independent.
5. **Custom root coroutines (`root_promise_base`, e.g. `corosio::tcp_server::launch_wrapper`):** User-defined root promises inherit `root_promise_base` and call `bind_chain(...)`.
6. **Non-coroutine roots (`root_work_base`, e.g. `awaitable_op_state` and callback bridges):** Non-coroutine operation states inherit `root_work_base` and call `bind_chain(...)`.

### 10. Why `await_context const*` Stays Separate

Same-executor environment overrides - `co_await run(sub_token)(b())` and `co_await run(sub_alloc)(b())` in `run_awaitable` (`include/boost/capy/ex/run.hpp`) - and Corosio's `timeout_awaitable` (`corosio/include/boost/corosio/detail/timeout_awaitable.hpp`) construct a child `await_context` inside the caller's frame and transfer directly into the inner operation. A single `chain_state` at the root therefore serves one or more nested `await_context` scopes along the call stack. Keeping `await_context const*` as the read-only parameter to `await_suspend(h, env)` preserves `const` correctness, keeps P4003's two-argument `await_suspend` signature intact, and lets `env->park(h)` produce an armed `coro_chain` pointing to the shared `chain_state`.

### 11. Move-Only `coro_chain` and `post(coro_chain&&)`

When a coroutine chain is running (`a` awaiting `task` `b`, `b` awaiting `task` `c`), control moves by symmetric transfer and `chain_state` sits untouched. Only when leaf `c` actually suspends at an executor, strand, synchronization primitive, or I/O operation does the awaiter call `env->park(h)`, which records `leaf_ = h` (and `alloc_ = env->frame_allocator`) and returns an 8-byte `coro_chain` owning that suspension.

Passing `coro_chain&&` to `Executor::post(coro_chain&&)` and `Executor::dispatch(coro_chain&&)` gives `std::unique_ptr`-style ownership transfer:

- **Inline `dispatch`:** Calls `c.release_handle()`, clearing `c.state_` and returning `leaf_` for symmetric transfer.
- **Queued `post`:** Moves `c` into a `chain_queue`, `work_queue`, `std::deque<coro_chain>`, or foreign handler. If `queue_.push_back(std::move(c))` throws `std::bad_alloc` before taking ownership, `c` remains intact in the caller so `run_async` or `tcp_server::launcher` can clean up an unstarted task cleanly, whereas an uncaught exception destroys `c` as the stack unwinds.
- **Normal wakeup:** Dequeuing `c` and calling `c.resume()` (or `c()`) clears `c.state_`, installs `alloc_` as the thread-local frame allocator, and resumes `leaf_`.

### 12. Single-Pass Shutdown via `execution_context::is_shutdown()`

When an armed `coro_chain` (or `work_item` holding a `chain_state`) is destroyed without being resumed, `chain_state::abandon()` runs:

- **Owner context is still running (`ex_ && !ex_.context().is_shutdown()`):** `state_->abandon()` flips `unwinding_` to `true`, sets `leaf_ = root_`, and calls `ex_.post(coro_chain{this})` so the root coroutine unwinds on its own executor thread.
- **Owner context has entered `shutdown()` (or `ex_` is empty on a 1-frame root like `strand_invoker` or `timeout_coro`):** Worker threads on that context have already stopped and joined before `shutdown()` began. `state_->abandon()` calls `std::exchange(root_, nullptr).destroy()` right in place. Inside the root `promise_type::~promise_type()` (or `root_work_base::on_abandon()`), the child task handle is destroyed before member destructors, so `c`, then `b`, then `a` unwind and return their frames to `resource_` while `chain_state`, `await_context`, and `work_guard` are still live in the root.

### 13. Shrinking `task<T>` Back to 8 Bytes

In `context_awaitable_promise_base`, `env_` starts as `nullptr` at `initial_suspend()`, becomes non-null in `set_environment(env)` when awaited, and `h.done()` becomes `true` at `final_suspend()`. Checking `env_ && !h.done() && !env_->is_unwinding()` inside `context_awaitable_promise_base::destroy_coro(h)` catches illegal destruction of a live awaited task while letting `task<T>` hold a single 8-byte `std::coroutine_handle<promise_type>`.

---

## Part V: Evaluation Against the Five Priorities

#### Priority 1: Performance

- **Symmetric transfer stays untouched.** Task-to-task `co_await` and `co_return` transfer directly from frame to frame via returned `std::coroutine_handle<>` values; `coro_chain` only participates when a leaf operation actually suspends.
- **Direct inline resume on pure coroutine queues; zero tag bits on mixed work queues.** `coro_chain::resume()` calls `chain_state::resume()` directly inline without an indirect call, while `work_item::resume()` dispatches through `frame_cb::resume` without pointer tag masking or branching.
- **Smaller hot-path types and denser coroutine frames:**

| Metric | Old Design | New Design (`coro_chain` + `work_queue`) | Improvement |
| - | - | - | - |
| `sizeof(task<T>)` | `16B` (`handle` + `bool lent_`) | `8B` (`handle` only) | **2x smaller** (fits in one register) |
| Queue handle size | `24B` (`continuation`) | `8B` (`coro_chain` / `work_item`) | **3x smaller** in `std::deque` / `std::vector` |
| Capy leaf awaiter scheduling fields | `40B` (`continuation` + `executor_ref`) | `8B` (`coro_chain`) | **5x smaller** (`32B` saved per frame) |
| Corosio `op_base` awaitable overhead | `24B` (`mutable continuation cont_`) | `0B` (passed by value to `coro_op::cont`) | **24B saved** in every Corosio awaitable |
| Range `when_all` / `when_any` | Heap `make_unique<continuation[]>(N)` | Intrusive stack list via `work_node::next` | **1 heap allocation eliminated** |

#### Priority 2: User Ergonomics

- Application code writes plain `task<T>` coroutines, launches them with `run_async(ex)(my_task())`, and composes them with `when_all`, `when_any`, and `run` with zero nursery or scope boilerplate.
- Both structured shutdown (`stop_source.request_stop()` followed by `pool.join()`) and abrupt scope exit (`pool.stop()` followed by `~thread_pool()`, or destroying an `io_context` with pending work) destroy local RAII guards in `c -> b -> a` order and release every coroutine frame cleanly.
- Because `coro_chain` and `work_item` implement `operator()()`, bridging to Boost.Asio or any move-only callable queue is a direct `asio::post(ioc, std::move(chain))` call, deleting `example/asio/api/abandon_guard.hpp`.

#### Priority 3: Fairly Resistant to Misuse

- **Impossible to forget `owner`.** Armed `coro_chain` instances are constructed through `env->park(h)` (plus `coro_chain::from_address(void*)` for kernel proactor round-trips), binding the root `chain_state` automatically (`BOOST_CAPY_ASSERT(chain)` catches uninitialized environments immediately in debug builds).
- **Compile-time ownership enforcement.** `coro_chain`, `chain_queue`, `work_item`, and `work_queue` are `[[nodiscard]]` / move-only (`copy` deleted), turning accidental copies or discarded `env->park(h)` calls into compiler errors.
- **Every container is real RAII.** Destroying a `chain_queue`, a `work_queue`, a `std::deque<coro_chain>`, or a `coro_op` in Corosio automatically unwinds or destroys every held item.
- **Zero `detail::` reach-ins.** `frame_cb`, `work_node`, `chain_state`, `coro_chain`, `chain_queue`, `work_item`, `work_queue`, `root_promise_base`, and `root_work_base` are all public types in `boost::capy`.

#### Priority 4: Pushes the Complexity to the Implementor of the Reactor/Event Loop

All subtle lifecycle rules live in `chain_state`, `chain_queue`, `work_queue`, and the reactor's `execution_context::service::shutdown()` implementation:

- Thread pools and strands store `chain_queue` and clear it after stopping worker threads and calling `shutdown()`.
- Readiness and `io_uring` reactors in Corosio store `capy::work_queue`, interleave `coro_chain`s and `scheduler_op`s in a single FIFO queue, and drain via `item.reset()`.
- Kernel proactors (`IOCP`) convert `coro_chain` to a raw `void*` token via `c.release_address()` when submitting `PostQueuedCompletionStatus` with `key_continuation` and reconstruct `coro_chain::from_address(p)` when reaping completions.

#### Priority 5: Minimizes Burden on the Framework Authors

Framework authors writing custom coroutine task types, custom awaitables, sender bridges, and callback bridges write straightforward RAII C++20 code:

- **Task-type authors (`ContextRunnable`):** Inherit `promise_type` from `context_awaitable_promise_base<promise_type>`, store a single `std::coroutine_handle<promise_type> h_;`, and call `promise_type::destroy_coro(h_)` in `~my_task()`.
- **Awaitable-type authors (`ContextAwaitable`):** Call `env->park(h)` at the point of suspension, store the returned `coro_chain` (or pass it by value into an I/O operation envelope), and call `chain.post()` or `dispatch_coro(ex, std::move(chain))` when ready.
- **Operation and callback authors (`work_node` / `root_work_base`):** Derive custom operations from `capy::work_node` to queue them in `capy::work_queue`, and derive non-coroutine roots (sender `operation_state`s or callback bridges) from `capy::root_work_base<Derived>` to await any `ContextAwaitable` without a coroutine trampoline.
