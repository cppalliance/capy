//
// Copyright (c) 2026 Steve Gerbino
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_WHEN_ALL_HPP
#define BOOST_CAPY_WHEN_ALL_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/detail/await_suspend_helper.hpp>
#include <boost/capy/detail/results_combinators.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/concept/context_awaitable.hpp>
#include <coroutine>
#include <boost/capy/detail/owned_range.hpp>
#include <boost/capy/ex/frame_alloc_mixin.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/ex/frame_allocator.hpp>
#include <boost/capy/task.hpp>

#include <atomic>
#include <cstddef>
#include <exception>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <stop_token>
#include <system_error>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

/*
    when_all runner ownership and completion protocol.

    Each branch runs in its own when_all_runner coroutine, which embeds
    a chain_state in its promise. Before posting to the caller's executor,
    the launcher initializes the runner's chain_state with bind_root(h, alloc)
    (leaving ex_ empty) so an unstarted runner that is discarded before it
    ever begins awaiting its child is destroyed in place by ~promise_type(),
    which calls lose_branch().

    Once the runner starts and reaches transform_awaiter::await_ready(),
    chain_.bind(self, ex, alloc) binds the executor for any subsequent
    child suspensions. Each finishing or unwinding branch decrements
    remaining_count_ in final_suspend(); only the final branch (when
    fetch_sub returns 1) either resets parent_ (if any branch was lost)
    or dispatches parent_ on caller_env->executor.
*/

namespace boost {
namespace capy {

namespace detail {

/** Holds the result of a single task within when_all.
*/
template<typename T>
struct result_holder
{
    std::optional<T> value_;

    void set(T&& v)
    {
        value_.emplace(std::move(v));
    }

    T get() &&
    {
        return std::move(*value_);
    }
};

/** Core shared state for when_all operations.

    Contains all members and methods common to both heterogeneous (variadic)
    and homogeneous (range) when_all implementations. State classes embed
    this via composition to avoid CRTP destructor ordering issues.

    @par Thread Safety
    Atomic operations protect exception capture and completion count.
*/
struct when_all_core
{
    std::atomic<std::size_t> remaining_count_;

    // Exception storage - first error wins, others discarded
    std::atomic<bool> has_exception_{false};
    std::exception_ptr first_exception_;

    // Member-order invariant: stop_source_ must precede parent_stop_callback_
    // so ~stop_callback() joins any in-flight callback before stop_source_ is destroyed.
    std::stop_source stop_source_;

    // Bridges parent's stop token to our stop_source
    struct stop_callback_fn
    {
        std::stop_source* source_;
        void operator()() const noexcept
        {
            // Stopping can lose the last branch and destroy the join,
            // with its source, before the request returns; the copy
            // keeps the stop state alive until then.
            std::stop_source keep = *source_;
            keep.request_stop();
        }
    };
    using stop_callback_t = std::stop_callback<stop_callback_fn>;
    std::optional<stop_callback_t> parent_stop_callback_;

    coro_chain parent_;
    await_context const* caller_env_ = nullptr;

    // Set when a branch is abandoned before finishing: the parent is
    // then abandoned rather than resumed.
    std::atomic<bool> lost_{false};

    /// Drop a share held by a runner that never finished.
    void lose_branch() noexcept
    {
        lost_.store(true, std::memory_order_relaxed);
        stop_source_.request_stop();
        if(remaining_count_.fetch_sub(1, std::memory_order_acq_rel) == 1)
        {
            auto parent = std::move(parent_);
            parent.reset();
        }
    }

    explicit when_all_core(std::size_t count) noexcept
        : remaining_count_(count)
    {
    }

    /** Capture an exception (first one wins). */
    void capture_exception(std::exception_ptr ep)
    {
        bool expected = false;
        if(has_exception_.compare_exchange_strong(
            expected, true, std::memory_order_relaxed))
            first_exception_ = ep;
    }
};

/** Shared state for heterogeneous when_all (variadic overload).

    @tparam Ts The result types of the tasks.
*/
template<typename... Ts>
struct when_all_state
{
    static constexpr std::size_t task_count = sizeof...(Ts);

    when_all_core core_;
    std::tuple<result_holder<Ts>...> results_;

    std::atomic<bool> has_error_{false};
    std::error_code first_error_;

    when_all_state()
        : core_(task_count)
    {
    }

    /** Record the first error (subsequent errors are discarded). */
    void record_error(std::error_code ec)
    {
        bool expected = false;
        if(has_error_.compare_exchange_strong(
            expected, true, std::memory_order_relaxed))
            first_error_ = ec;
    }
};

/** Shared state for homogeneous when_all (range overload).

    Stores extracted results payloads in a vector indexed by task
    position. Tracks the first error_code for error propagation.

    @tparam T The payload type extracted from `results`.
*/
template<typename T, bool IsVoid = false>
struct when_all_homogeneous_state
{
    when_all_core core_;
    std::vector<std::optional<T>> results_;

    std::atomic<bool> has_error_{false};
    std::error_code first_error_;

    explicit when_all_homogeneous_state(std::size_t count)
        : core_(count)
        , results_(count)
    {
    }

    void set_result(std::size_t index, T&& value)
    {
        results_[index].emplace(std::move(value));
    }

    /** Record the first error (subsequent errors are discarded). */
    bool record_error(std::error_code ec) noexcept
    {
        if(has_error_.load(std::memory_order_relaxed))
            return false;
        bool expected = false;
        if(has_error_.compare_exchange_strong(
            expected, true, std::memory_order_relaxed))
        {
            first_error_ = ec;
            return true;
        }
        return false;
    }
};

/** Specialization for void `results` children (no payload storage). */
template<typename T>
struct when_all_homogeneous_state<T, true>
{
    when_all_core core_;

    std::atomic<bool> has_error_{false};
    std::error_code first_error_;

    explicit when_all_homogeneous_state(std::size_t count)
        : core_(count)
    {
    }

    /** Record the first error (subsequent errors are discarded). */
    bool record_error(std::error_code ec) noexcept
    {
        if(has_error_.load(std::memory_order_relaxed))
            return false;
        bool expected = false;
        if(has_error_.compare_exchange_strong(
            expected, true, std::memory_order_relaxed))
        {
            first_error_ = ec;
            return true;
        }
        return false;
    }
};

/** Wrapper coroutine that intercepts task completion for when_all.

    Parameterized on StateType to work with both heterogeneous (variadic)
    and homogeneous (range) state types. All state types expose their
    shared members through a `core_` member of type when_all_core.

    @tparam StateType The state type (when_all_state or when_all_homogeneous_state).
*/
template<typename StateType>
struct when_all_runner
{
    struct promise_type
        : detail::process_frame_mixin
    {
        StateType* state_ = nullptr;
        await_context env_;
        // Owns the branch's segment.
        chain_state chain_;
        bool done_ = false;

        ~promise_type()
        {
            if(!done_ && state_)
                state_->core_.lose_branch();
        }

        when_all_runner get_return_object() noexcept
        {
            return when_all_runner(
                std::coroutine_handle<promise_type>::from_promise(*this));
        }

        std::suspend_always initial_suspend() noexcept
        {
            return {};
        }

        auto final_suspend() noexcept
        {
            struct awaiter
            {
                promise_type* p_;
                bool await_ready() const noexcept { return false; }
                auto await_suspend(std::coroutine_handle<> h) noexcept
                {
                    auto& core = p_->state_->core_;
                    auto* counter = &core.remaining_count_;
                    auto* lost = &core.lost_;
                    auto* caller_env = core.caller_env_;
                    auto& parent = core.parent_;

                    p_->done_ = true;
                    // Resumed to unwind its abandoned branch: lost, not
                    // finished. Stop is requested while this branch
                    // still holds its share.
                    if(p_->chain_.abandoned())
                    {
                        lost->store(true, std::memory_order_relaxed);
                        core.stop_source_.request_stop();
                    }
                    h.destroy();

                    auto remaining = counter->fetch_sub(1, std::memory_order_acq_rel);
                    if(remaining != 1)
                        return detail::symmetric_transfer(std::noop_coroutine());
                    if(lost->load(std::memory_order_relaxed))
                    {
                        auto p = std::move(parent);
                        p.reset();
                        return detail::symmetric_transfer(std::noop_coroutine());
                    }
                    return detail::symmetric_transfer(caller_env->executor.dispatch(std::move(parent)));
                }
                void await_resume() const noexcept {} // LCOV_EXCL_LINE final_suspend awaiter, never resumed
            };
            return awaiter{this};
        }

        void return_void() noexcept {}

        void unhandled_exception() noexcept
        {
            state_->core_.capture_exception(std::current_exception());
            state_->core_.stop_source_.request_stop();
        }

        // Not context_awaiter: a child whose await_suspend throws has
        // failed, and must reach unhandled_exception rather than terminate.
        template<class Awaitable>
        struct transform_awaiter
        {
            Awaitable& a_;
            promise_type* p_;

            bool await_ready()
            {
                p_->chain_.bind(
                    std::coroutine_handle<promise_type>::from_promise(*p_),
                    p_->env_.executor,
                    p_->env_.frame_allocator);
                return a_.await_ready();
            }

            auto await_resume()
            {
#ifndef NDEBUG
                BOOST_CAPY_ASSERT(!p_->env_.is_parked());
#endif
                using R = std::remove_cvref_t<decltype(a_.await_resume())>;
                set_current_frame_allocator(p_->env_.frame_allocator);
                if(p_->chain_.abandoned())
                    return std::optional<R>();
                return std::optional<R>(a_.await_resume());
            }

            template<class Promise>
            auto await_suspend(std::coroutine_handle<Promise> h)
            {
                using R = decltype(a_.await_suspend(h, &p_->env_));
                if constexpr (!std::is_void_v<R> && !std::is_same_v<R, bool>)
                    return detail::symmetric_transfer_from(
                        h, a_.await_suspend(h, &p_->env_));
                else
                    return a_.await_suspend(h, &p_->env_);
            }
        };

        template<class Awaitable>
        auto await_transform(Awaitable&& a)
        {
            using A = std::decay_t<Awaitable>;
            if constexpr (ContextAwaitable<A>)
            {
                return transform_awaiter<A>{a, this};
            }
            else
            {
                static_assert(ContextAwaitable<A>, "requires ContextAwaitable");
            }
        }
    };

    std::coroutine_handle<promise_type> h_;

    explicit when_all_runner(std::coroutine_handle<promise_type> h) noexcept
        : h_(h)
    {
    }

    ~when_all_runner()
    {
        if(h_)
            h_.destroy();
    }

    // Enable move for all clang versions - some versions need it
    when_all_runner(when_all_runner&& other) noexcept
        : h_(std::exchange(other.h_, nullptr))
    {
    }

    when_all_runner(when_all_runner const&) = delete;
    when_all_runner& operator=(when_all_runner const&) = delete;
    when_all_runner& operator=(when_all_runner&&) = delete;

    auto release() noexcept
    {
        return std::exchange(h_, nullptr);
    }
};

/** Create a `results`-aware runner for a single awaitable (range path).

    Checks the error code, records errors and requests stop on failure,
    or extracts the payload on success.
*/
template<ContextAwaitable Awaitable, typename StateType>
when_all_runner<StateType>
make_when_all_homogeneous_runner(Awaitable* inner, StateType* state, std::size_t index)
{
    // Taken from the join's storage only once running, into a local:
    // a runner destroyed unstarted owns no branch, and one destroyed
    // unfinished destroys it before its promise reports the loss.
    Awaitable a(std::move(*inner));
    auto r = co_await a;
    if(!r)
        co_return;
    auto& result = *r;

    if(std::get<0>(result))
    {
        if(state->record_error(std::get<0>(result)))
            state->core_.stop_source_.request_stop();
    }
    else
    {
        if constexpr (!is_void_results_v<awaitable_result_t<Awaitable>>)
        {
            state->set_result(index,
                extract_results_payload(std::move(result)));
        }
    }
}

/** Create a runner for `results` children that requests stop on ec. */
template<std::size_t Index, ContextAwaitable Awaitable, typename... Ts>
when_all_runner<when_all_state<Ts...>>
make_when_all_results_runner(Awaitable* inner, when_all_state<Ts...>* state)
{
    // Taken from the join's storage only once running, into a local:
    // a runner destroyed unstarted owns no branch, and one destroyed
    // unfinished destroys it before its promise reports the loss.
    Awaitable a(std::move(*inner));
    auto r = co_await a;
    if(!r)
        co_return;
    auto ec = std::get<0>(*r);
    std::get<Index>(state->results_).set(std::move(*r));

    if(ec)
    {
        state->record_error(ec);
        state->core_.stop_source_.request_stop();
    }
}

/** Posts pre-created runners concurrently on the caller's executor. */
template<typename StateType>
class when_all_post_launcher
{
    work_queue* pending_;
    StateType* state_;

public:
    when_all_post_launcher(
        work_queue* pending,
        StateType* state) noexcept
        : pending_(pending)
        , state_(state)
    {
    }

    bool await_ready() const noexcept
    {
        return false;
    }

    std::coroutine_handle<> await_suspend(
        std::coroutine_handle<> continuation, await_context const* caller_env)
    {
        state_->core_.parent_ = caller_env->park(continuation);
        state_->core_.caller_env_ = caller_env;

        if(caller_env->stop_token.stop_possible())
        {
            state_->core_.parent_stop_callback_.emplace(
                caller_env->stop_token,
                when_all_core::stop_callback_fn{&state_->core_.stop_source_});
        }

        auto token = state_->core_.stop_source_.get_token();
        auto ex = caller_env->executor;
        auto* alloc = caller_env->frame_allocator;
        auto* st = state_;
        work_queue q = std::move(*pending_);

        using promise_t = typename when_all_runner<StateType>::promise_type;
        while(auto w = q.pop())
        {
            auto* cs = static_cast<chain_state*>(w.target());
            auto h = std::coroutine_handle<promise_t>::from_address(
                cs->handle().address());
            auto& rp = h.promise();
            rp.state_ = st;
            rp.env_ = await_context{ex, token, alloc, &rp.chain_};
            rp.chain_.bind_root(h, alloc);
            ex.post(std::move(w));
        }

        return std::noop_coroutine();
    }

    void await_resume() const noexcept {}
};

template<typename StateType>
void enqueue_when_all_runner(
    work_queue& pending,
    when_all_runner<StateType>&& runner) noexcept
{
    auto h = runner.release();
    auto& rp = h.promise();
    rp.chain_.bind_root(h, nullptr);
    rp.chain_.arm_root();
    pending.push(coro_chain::from_address(&rp.chain_));
}

template<typename StateType, typename Tuple, std::size_t... Is>
void enqueue_variadic_when_all_runners(
    work_queue& pending,
    Tuple& awaitables,
    StateType* state,
    std::index_sequence<Is...>)
{
    (..., enqueue_when_all_runner(
        pending,
        make_when_all_results_runner<Is>(&std::get<Is>(awaitables), state)));
}

/** Helper to extract a single result from state.
    This is a separate function to work around a GCC-11 ICE that occurs
    when using nested immediately-invoked lambdas with pack expansion.
*/
template<std::size_t I, typename... Ts>
auto extract_single_result(when_all_state<Ts...>& state)
{
    return std::move(std::get<I>(state.results_)).get();
}

/** Extract all results from state as a tuple.
*/
template<typename... Ts>
auto extract_results(when_all_state<Ts...>& state)
{
    return [&]<std::size_t... Is>(std::index_sequence<Is...>) {
        // Explicit element types: CTAD would collapse a single
        // `results` child via the tuple copy deduction guide
        return std::tuple<
            decltype(extract_single_result<Is>(state))...>(
                extract_single_result<Is>(state)...);
    }(std::index_sequence_for<Ts...>{});
}

template<typename RangeParam>
auto when_all_range_impl(RangeParam awaitables)
    -> task<results<std::vector<
        results_payload_t<
            awaitable_result_t<std::ranges::range_value_t<RangeParam>>>>>>
{
    using Awaitable = std::ranges::range_value_t<RangeParam>;
    using PayloadT = results_payload_t<awaitable_result_t<Awaitable>>;
    using OwnedRange = owned_range_t<RangeParam>;

    auto const raw_count = std::ranges::size(awaitables);
    if(raw_count == 0)
        throw std::invalid_argument("when_all requires at least one awaitable");
    auto const count = static_cast<std::size_t>(raw_count);

    OwnedRange owned_awaitables = own_range(std::forward<RangeParam>(awaitables));

    when_all_homogeneous_state<PayloadT, false> state(count);
    work_queue pending;
    std::size_t index = 0;
    for(auto&& a : owned_awaitables)
    {
        enqueue_when_all_runner(
            pending,
            make_when_all_homogeneous_runner(&a, &state, index));
        ++index;
    }

    co_await when_all_post_launcher(&pending, &state);

    if(state.core_.first_exception_)
        std::rethrow_exception(state.core_.first_exception_);

    if(state.has_error_.load(std::memory_order_relaxed))
        co_return results<std::vector<PayloadT>>{state.first_error_, {}};

    std::vector<PayloadT> values;
    values.reserve(count);
    for(auto& opt : state.results_)
        values.push_back(std::move(*opt));

    co_return results<std::vector<PayloadT>>{std::error_code(), std::move(values)};
}

template<typename RangeParam>
auto when_all_void_range_impl(RangeParam awaitables) -> task<results<>>
{
    using OwnedRange = owned_range_t<RangeParam>;

    auto const raw_count = std::ranges::size(awaitables);
    if(raw_count == 0)
        throw std::invalid_argument("when_all requires at least one awaitable");
    auto const count = static_cast<std::size_t>(raw_count);

    OwnedRange owned_awaitables = own_range(std::forward<RangeParam>(awaitables));

    when_all_homogeneous_state<std::tuple<>, true> state(count);
    work_queue pending;
    std::size_t index = 0;
    for(auto&& a : owned_awaitables)
    {
        enqueue_when_all_runner(
            pending,
            make_when_all_homogeneous_runner(&a, &state, index));
        ++index;
    }

    co_await when_all_post_launcher(&pending, &state);

    if(state.core_.first_exception_)
        std::rethrow_exception(state.core_.first_exception_);

    if(state.has_error_.load(std::memory_order_relaxed))
        co_return results<>{state.first_error_};

    co_return results<>{};
}

} // namespace detail

/** Asynchronously execute a range of `results`-returning awaitables concurrently.

    Posts every awaitable to the caller's executor, in input order, and
    waits for all to complete. The executor decides the order they start.
    On success, extracted payloads are collected in a vector preserving
    input order. The first error_code makes a stop request that every
    sibling observes, and is propagated in the outer results.
    Exceptions always beat error codes.

    @li All child awaitables run concurrently on the caller's executor.
    @li Payloads are returned as a vector in input order.
    @li First error_code wins and makes a stop request that siblings observe.
    @li Exception always beats error_code.
    @li Completes only after all children have finished.

    @par Effects when awaited

    Takes ownership of the range, creates one wrapper coroutine per
    element, then posts every wrapper to the caller's executor. All
    children therefore run concurrently, each awaited with the caller's
    executor and frame allocator and with a stop token owned by this
    operation.

    Awaiting an empty range throws `std::invalid_argument` before any
    child is started.

    A stop request is made on the operation's own stop token when:

    @li a child returns a non-zero `ec`, or
    @li a child exits via an exception, or
    @li the caller's stop token is triggered.

    Every sibling observes that request through the stop token it was
    awaited with. The request does not end the operation: the await
    completes only after every child has finished.

    @par Result when awaited
    An object of type `results<std::vector<PayloadT>>` destructuring as
    `[ec, values]`, where `PayloadT` is the payload of one child's
    `results`. The payload of `results<T>` is `T`. The payload of any
    other `results<Ts...>` is `std::tuple<Ts...>`.

    `ec` is the first non-zero `ec` returned by a child, in
    completion order rather than input order. The `ec` of every other
    child is discarded.

    On success, `values` holds one payload per element of the input
    range, in input order. If `ec` is set, `values` is empty: the
    payloads of the children that did succeed are discarded.

    If any child exits via an exception, the first such exception is
    rethrown instead of returning a result, even when a child also
    reported an `ec`.

    @par Postconditions when awaited
    Every child has finished. `ec` is success only if every child
    returned success. If `ec` is success, `values` holds one
    payload per input awaitable; otherwise `values` is empty.

    @par Remarks
    Cancellation follows the stop token of the caller's
    @ref await_context.

    @par Thread Safety
    The returned task must be awaited from a single execution context.
    Child awaitables execute concurrently but complete through the caller's
    executor.

    @par Exception Safety
    If a child throws, the first child exception is rethrown after
    all children complete (exception beats error_code).

    @throws std::invalid_argument When awaited, if the range is empty.

    @note If a branch's coroutine is abandoned before it finishes,
        `when_all` requests stop on the remaining branches. Teardown
        of the branch's execution context is one such case. Once the
        last branch has finished or been abandoned, the awaiting
        parent is abandoned rather than resumed.

    @par Example
    @par !example example_1


    @param awaitables Range of `results`-returning awaitables to execute
        concurrently (must not be empty).
        The task refers to the range until the await starts. If the
        range is a temporary and the task is awaited after the
        full-expression that created it, the behavior is undefined.
        A forward range whose elements are lvalues is copied, or moved
        when passed as an rvalue. The elements of any other range are
        moved into a vector. Copying an owning container of move-only
        elements, such as `std::vector<task<...>>`, is ill-formed, so
        pass it as an rvalue. A view such as `std::span` is copied and
        its elements are moved from, so their storage must remain valid
        until the await completes.

    @return A task yielding `results<std::vector<PayloadT>>`.

    @see @ref ContextAwaitableRange, @ref when_any
*/
template<ContextAwaitableRange R>
    requires detail::is_results_v<
        awaitable_result_t<std::ranges::range_value_t<R>>>
    && (!detail::is_void_results_v<
            awaitable_result_t<std::ranges::range_value_t<R>>>)
[[nodiscard]] auto when_all(R&& awaitables)
    -> task<results<std::vector<
        detail::results_payload_t<
            awaitable_result_t<std::ranges::range_value_t<R>>>>>>
{
    if constexpr (!std::is_lvalue_reference_v<R> &&
        std::movable<std::remove_cvref_t<R>>)
    {
        return detail::when_all_range_impl<std::remove_cvref_t<R>>(
            std::move(awaitables));
    }
    else
    {
        return detail::when_all_range_impl<R&&>(
            std::forward<R>(awaitables));
    }
}

/** Asynchronously execute a range of void `results`-returning awaitables concurrently.

    Posts every awaitable to the caller's executor, in input order, and
    waits for all to complete. The executor decides the order they start.
    Since all awaitables return results<>, no payload values are
    collected. The first error_code makes a stop request that every
    sibling observes, and is propagated. Exceptions always beat error
    codes.

    @par Effects when awaited

    Takes ownership of the range, creates one wrapper coroutine per
    element, then posts every wrapper to the caller's executor. All
    children therefore run concurrently, each awaited with the caller's
    executor and frame allocator and with a stop token owned by this
    operation.

    Awaiting an empty range throws `std::invalid_argument` before any
    child is started.

    A stop request is made on the operation's own stop token when:

    @li a child returns a non-zero `ec`, or
    @li a child exits via an exception, or
    @li the caller's stop token is triggered.

    Every sibling observes that request through the stop token it was
    awaited with. The request does not end the operation: the await
    completes only after every child has finished.

    @par Result when awaited
    An object of type `results<>` destructuring as `[ec]`. The children
    have no payloads, so nothing else is reported.

    `ec` is the first non-zero `ec` returned by a child, in
    completion order rather than input order. The `ec` of every other
    child is discarded.

    If any child exits via an exception, the first such exception is
    rethrown instead of returning a result, even when a child also
    reported an `ec`.

    @par Postconditions when awaited
    Every child has finished. `ec` is success only if every child
    returned success.

    @par Remarks
    Cancellation follows the stop token of the caller's
    @ref await_context.

    @par Thread Safety
    The returned task must be awaited from a single execution context.
    Child awaitables execute concurrently but complete through the caller's
    executor.

    @par Exception Safety
    If a child throws, the first child exception is rethrown after
    all children complete (exception beats error_code).

    @throws std::invalid_argument When awaited, if the range is empty.

    @note If a branch's coroutine is abandoned before it finishes,
        `when_all` requests stop on the remaining branches. Teardown
        of the branch's execution context is one such case. Once the
        last branch has finished or been abandoned, the awaiting
        parent is abandoned rather than resumed.

    @par Example
    @par !example example_2


    @param awaitables Range of `results<>`-returning awaitables to
        execute concurrently (must not be empty).
        The task refers to the range until the await starts. If the
        range is a temporary and the task is awaited after the
        full-expression that created it, the behavior is undefined.
        A forward range whose elements are lvalues is copied, or moved
        when passed as an rvalue. The elements of any other range are
        moved into a vector. Copying an owning container of move-only
        elements, such as `std::vector<task<...>>`, is ill-formed, so
        pass it as an rvalue. A view such as `std::span` is copied and
        its elements are moved from, so their storage must remain valid
        until the await completes.

    @return A task yielding `results<>` whose `ec` is the first child error, if any.

    @see @ref ContextAwaitableRange, @ref when_any
*/
template<ContextAwaitableRange R>
    requires detail::is_results_v<
        awaitable_result_t<std::ranges::range_value_t<R>>>
    && detail::is_void_results_v<
            awaitable_result_t<std::ranges::range_value_t<R>>>
[[nodiscard]] auto when_all(R&& awaitables) -> task<results<>>
{
    if constexpr (!std::is_lvalue_reference_v<R> &&
        std::movable<std::remove_cvref_t<R>>)
    {
        return detail::when_all_void_range_impl<std::remove_cvref_t<R>>(
            std::move(awaitables));
    }
    else
    {
        return detail::when_all_void_range_impl<R&&>(
            std::forward<R>(awaitables));
    }
}

/** Asynchronously execute `results`-returning awaitables concurrently, inspecting error codes.

    Overload selected when all children return results<Ts...>.
    The error_code is lifted out of each child into a single outer
    results. On success all values are returned; on failure the
    first error_code wins.

    @par Effects when awaited

    Creates and posts one wrapper coroutine per argument to the caller's
    executor, in argument order. All children therefore run concurrently,
    each awaited with the caller's executor and frame allocator and with
    a stop token owned by this operation. The overload requires at least
    one awaitable, so there is no empty case.

    A stop request is made on the operation's own stop token when:

    @li a child returns a non-zero `ec`, or
    @li a child exits via an exception, or
    @li the caller's stop token is triggered.

    Every sibling observes that request through the stop token it was
    awaited with. The request does not end the operation: the await
    completes only after every child has finished.

    @par Result when awaited
    An object of type `results<P1, ..., Pn>` destructuring as
    `[ec, v1, ..., vn]`, where `Pi` is the payload of the i-th child's
    `results`. The payload of `results<T>` is `T`. The payload of any
    other `results<Ts...>` is `std::tuple<Ts...>`.

    `ec` is the first non-zero `ec` returned by a child, in
    completion order rather than argument order. The `ec` of every other
    child is discarded.

    Each `vi` is the payload the i-th child itself returned, even
    when that child or a sibling reported an `ec`. A failed child
    therefore still contributes whatever payload it produced. This
    differs from the range overloads, which discard all payloads once any
    child fails.

    If any child exits via an exception, the first such exception is
    rethrown instead of returning a result, even when a child also
    reported an `ec`.

    @par Postconditions when awaited
    Every child has finished. Each `vi` holds the i-th child's payload,
    and `ec` is success only if every child returned success.

    @par Remarks
    Cancellation follows the stop token of the caller's
    @ref await_context.

    @par Thread Safety
    The returned task must be awaited from a single execution context.
    Child awaitables execute concurrently but complete through the caller's
    executor.

    @par Exception Safety
    If a child throws, the first child exception is rethrown after
    all children complete (exception beats error_code).

    @note If a branch's coroutine is abandoned before it finishes,
        `when_all` requests stop on the remaining branches. Teardown
        of the branch's execution context is one such case. Once the
        last branch has finished or been abandoned, the awaiting
        parent is abandoned rather than resumed.

    @par Example
    @par !example example_3

    @param awaitables One or more awaitables each returning
        results<Ts...>.

    @return A task yielding `results<P1, ..., Pn>`.

    @see @ref ContextAwaitable, @ref when_any
*/
template<ContextAwaitable... As>
    requires (sizeof...(As) > 0)
          && detail::all_results_awaitables<As...>
[[nodiscard]] auto when_all(As... awaitables)
    -> task<results<
        detail::results_payload_t<awaitable_result_t<As>>...>>
{
    using result_type = results<
        detail::results_payload_t<awaitable_result_t<As>>...>;

    detail::when_all_state<awaitable_result_t<As>...> state;
    std::tuple<As...> awaitable_tuple(std::move(awaitables)...);
    work_queue pending;
    detail::enqueue_variadic_when_all_runners(
        pending, awaitable_tuple, &state, std::index_sequence_for<As...>{});

    co_await detail::when_all_post_launcher(&pending, &state);

    // Exception always wins over error_code
    if(state.core_.first_exception_)
        std::rethrow_exception(state.core_.first_exception_);

    std::error_code ec;
    if(state.has_error_.load(std::memory_order_relaxed))
        ec = state.first_error_;
    co_return detail::build_when_all_results<result_type>(
        ec, detail::extract_results(state));
}

} // namespace capy
} // namespace boost

#endif
