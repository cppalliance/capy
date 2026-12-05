//
// Copyright (c) 2026 Michael Vandeberg
// Copyright (c) 2026 Steve Gerbino
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_WHEN_ANY_HPP
#define BOOST_CAPY_WHEN_ANY_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/detail/results_combinators.hpp>
#include <boost/capy/coro_chain.hpp>
#include <boost/capy/concept/executor.hpp>
#include <boost/capy/concept/context_awaitable.hpp>
#include <coroutine>
#include <boost/capy/ex/executor_ref.hpp>
#include <boost/capy/detail/owned_range.hpp>
#include <boost/capy/ex/frame_alloc_mixin.hpp>
#include <boost/capy/ex/frame_allocator.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/task.hpp>

#include <array>
#include <atomic>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <stop_token>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

/*
   when_any - Race multiple results tasks, select first success
   =============================================================

   OVERVIEW:
   ---------
   when_any launches N results-returning tasks concurrently. A task
   wins by returning !ec; errors and exceptions do not win. Once a
   winner is found, stop is requested for siblings and the winner's
   payload is returned. If no winner exists (all fail), one of the
   failures is surfaced (an error_code at variant index 0, or a child's
   exception rethrown); which one is unspecified.

   ARCHITECTURE:
   -------------
   The design mirrors when_all but with inverted completion semantics:

     when_all:  complete when remaining_count reaches 0 (all done)
     when_any:  complete when has_winner becomes true (first done)
                BUT still wait for remaining_count to reach 0 for cleanup

   Key components:
     - when_any_core:    Shared state tracking winner and completion
     - when_any_results_runner: Wrapper coroutine for each child task
     - when_any_results_launcher/when_any_results_homogeneous_launcher:
                          Awaitables that start all runners concurrently

   CRITICAL INVARIANTS:
   --------------------
   1. Only a task returning !ec can become the winner (via atomic CAS)
   2. All tasks must complete before parent resumes (cleanup safety)
   3. Stop is requested immediately when winner is determined
   4. Exceptions and errors do not claim winner status

   POSITIONAL VARIANT:
   -------------------
   The variadic overload returns std::variant<error_code, R1, R2, ..., Rn>.
   Index 0 is error_code (failure/no-winner). Index 1..N identifies the
   winning child and carries its payload.

   RANGE OVERLOAD:
   ---------------
   The range overload returns variant<error_code, pair<size_t, T>> for
   non-void children or variant<error_code, size_t> for void children.

   MEMORY MODEL:
   -------------
   Synchronization chain from winner's write to parent's read:

   1. Winner thread writes result_ (non-atomic)
   2. Winner thread calls signal_completion() -> fetch_sub(acq_rel) on remaining_count_
   3. Last task thread (may be winner or non-winner) calls signal_completion()
      -> fetch_sub(acq_rel) on remaining_count_, observing count becomes 0
   4. Last task returns caller_ex_.dispatch(continuation_) via symmetric transfer
   5. Parent coroutine resumes and reads result_

   Synchronization analysis:
   - All fetch_sub operations on remaining_count_ form a release sequence
   - Winner's fetch_sub releases; subsequent fetch_sub operations participate
     in the modification order of remaining_count_
   - Last task's fetch_sub(acq_rel) synchronizes-with prior releases in the
     modification order, establishing happens-before from winner's writes
   - Executor dispatch() is expected to provide queue-based synchronization
     (release-on-post, acquire-on-execute) completing the chain to parent
   - Even inline executors work (same thread = sequenced-before)

   EXCEPTION SEMANTICS:
   --------------------
   Exceptions do NOT claim winner status. If a child throws, the exception
   is recorded but the combinator keeps waiting for a success. Only when
   all children complete without a winner is a failure surfaced. There is
   no priority between errors and exceptions, and no guarantee about which
   child's failure is reported: the result either returns an error_code at
   variant index 0 or rethrows a child's exception.
*/

namespace boost {
namespace capy {

namespace detail {

/** Core shared state for when_any operations.

    Contains all members and methods common to both heterogeneous (variadic)
    and homogeneous (range) when_any implementations. State classes embed
    this via composition to avoid CRTP destructor ordering issues.

    @par Thread Safety
    Atomic operations protect winner selection and completion count.
*/
struct when_any_core
{
    std::atomic<std::size_t> remaining_count_;
    std::size_t winner_index_{0};
    std::exception_ptr winner_exception_;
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

    // Placed last to avoid padding (1-byte atomic followed by 8-byte aligned members)
    std::atomic<bool> has_winner_{false};

    explicit when_any_core(std::size_t count) noexcept
        : remaining_count_(count)
    {
    }

    /** Atomically claim winner status; exactly one task succeeds. */
    bool try_win(std::size_t index) noexcept
    {
        bool expected = false;
        if(has_winner_.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel))
        {
            winner_index_ = index;
            stop_source_.request_stop();
            return true;
        }
        return false;
    }

    /** @pre try_win() returned true. */
    void set_winner_exception(std::exception_ptr ep) noexcept
    {
        winner_exception_ = ep;
    }

    // Runners signal completion directly via final_suspend; no member function needed.
};

} // namespace detail

namespace detail {

// State for `results`-aware when_any: only !ec wins.
template<typename... Ts>
struct when_any_results_state
{
    static constexpr std::size_t task_count = sizeof...(Ts);
    using variant_type = std::variant<std::error_code, Ts...>;

    when_any_core core_;
    std::optional<variant_type> result_;

    // A failure (error or exception) for the all-fail case. record_error
    // and record_exception overwrite each other, so which one survives is
    // unspecified (no priority between errors and exceptions).
    std::mutex failure_mu_;
    std::error_code last_error_;
    std::exception_ptr last_exception_;

    when_any_results_state()
        : core_(task_count)
    {
    }

    void record_error(std::error_code ec)
    {
        std::lock_guard lk(failure_mu_);
        last_error_ = ec;
        last_exception_ = nullptr;
    }

    void record_exception(std::exception_ptr ep)
    {
        std::lock_guard lk(failure_mu_);
        last_exception_ = ep;
        last_error_ = {};
    }
};

// Wrapper coroutine for `results`-aware when_any children.
// unhandled_exception records the exception but does NOT claim winner status.
template<typename StateType>
struct when_any_results_runner
{
    struct promise_type
        : detail::process_frame_mixin
    {
        StateType* state_ = nullptr;
        std::size_t index_ = 0;
        await_context env_;
        // Owns the branch's segment.
        chain_state chain_;
        bool done_ = false;

        ~promise_type()
        {
            if(!done_ && state_)
                state_->core_.lose_branch();
        }

        when_any_results_runner get_return_object() noexcept
        {
            return when_any_results_runner(
                std::coroutine_handle<promise_type>::from_promise(*this));
        }

        std::suspend_always initial_suspend() noexcept { return {}; }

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

        // Exceptions do NOT win in `results` when_any
        void unhandled_exception() noexcept
        {
            state_->record_exception(std::current_exception());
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
                using R = decltype(a_.await_resume());
                bool const unwinding = p_->chain_.abandoned();
                if constexpr (std::is_void_v<R>)
                {
                    if(unwinding)
                        return false;
                    a_.await_resume();
                    return true;
                }
                else if constexpr (std::is_reference_v<R>)
                {
                    using Ref = std::reference_wrapper<std::remove_reference_t<R>>;
                    if(unwinding)
                        return std::optional<Ref>();
                    return std::optional<Ref>(a_.await_resume());
                }
                else
                {
                    if(unwinding)
                        return std::optional<R>();
                    return std::optional<R>(a_.await_resume());
                }
            }

            template<class Promise>
            auto await_suspend(std::coroutine_handle<Promise> h)
            {
                using R = decltype(a_.await_suspend(h, &p_->env_));
                if constexpr (std::is_same_v<R, std::coroutine_handle<>>)
                    return detail::symmetric_transfer(a_.await_suspend(h, &p_->env_));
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
                static_assert(sizeof(A) == 0, "requires ContextAwaitable");
            }
        }
    };

    std::coroutine_handle<promise_type> h_;

    explicit when_any_results_runner(std::coroutine_handle<promise_type> h) noexcept
        : h_(h)
    {
    }

    when_any_results_runner(when_any_results_runner&& other) noexcept
        : h_(std::exchange(other.h_, nullptr))
    {
    }

    when_any_results_runner(when_any_results_runner const&) = delete;
    when_any_results_runner& operator=(when_any_results_runner const&) = delete;
    when_any_results_runner& operator=(when_any_results_runner&&) = delete;

    auto release() noexcept
    {
        return std::exchange(h_, nullptr);
    }
};

// Runner coroutine: only tries to win when the child returns !ec.
template<std::size_t I, ContextAwaitable Awaitable, typename StateType>
when_any_results_runner<StateType>
make_when_any_results_runner(Awaitable* inner, StateType* state)
{
    // Taken from the join's storage only once running, into a local:
    // a runner destroyed unstarted owns no branch, and one destroyed
    // unfinished destroys it before its promise reports the loss.
    Awaitable a(std::move(*inner));
    auto r = co_await a;
    if(!r)
        co_return;
    auto& result = *r;

    if(!std::get<0>(result))
    {
        // Success: try to claim winner
        if(state->core_.try_win(I))
        {
            try
            {
                state->result_.emplace(
                    std::in_place_index<I + 1>,
                    detail::extract_results_payload(std::move(result)));
            }
            catch(...)
            {
                state->core_.set_winner_exception(std::current_exception());
            }
        }
    }
    else
    {
        // Error: record but don't win
        state->record_error(std::get<0>(result));
    }
}

// Launcher for `results`-aware when_any.
template<ContextAwaitable... Awaitables>
class when_any_results_launcher
{
    using state_type = when_any_results_state<
        results_payload_t<awaitable_result_t<Awaitables>>...>;

    std::tuple<Awaitables...>* tasks_;
    state_type* state_;

public:
    when_any_results_launcher(
        std::tuple<Awaitables...>* tasks,
        state_type* state)
        : tasks_(tasks)
        , state_(state)
    {
    }

    bool await_ready() const noexcept
    {
        return sizeof...(Awaitables) == 0;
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
                when_any_core::stop_callback_fn{&state_->core_.stop_source_});

            if(caller_env->stop_token.stop_requested())
                state_->core_.stop_source_.request_stop();
        }

        auto token = state_->core_.stop_source_.get_token();
        launch_all(std::index_sequence_for<Awaitables...>{},
            caller_env->executor, token);

        return std::noop_coroutine();
    }

    void await_resume() const noexcept {}

private:
    template<std::size_t... Is>
    void launch_all(std::index_sequence<Is...>,
        executor_ref ex, std::stop_token token)
    {
        (..., launch_one<Is>(ex, token));
    }

    template<std::size_t I>
    void launch_one(executor_ref caller_ex, std::stop_token token)
    {
        auto runner = make_when_any_results_runner<I>(
            &std::get<I>(*tasks_), state_);

        auto h = runner.release();
        auto& rp = h.promise();
        rp.state_ = state_;
        rp.index_ = I;
        rp.env_ = await_context{caller_ex, token,
            state_->core_.caller_env_->frame_allocator,
            &rp.chain_};
        rp.chain_.bind_root(h, rp.env_.frame_allocator);
        rp.chain_.arm_root();

        caller_ex.post(coro_chain::from_address(&rp.chain_));
    }
};

/** Shared state for homogeneous `results`-aware when_any (range overload).

    @tparam T The payload type extracted from `results`.
*/
template<typename T>
struct when_any_results_homogeneous_state
{
    when_any_core core_;
    std::optional<T> result_;

    std::mutex failure_mu_;
    std::error_code last_error_;
    std::exception_ptr last_exception_;

    explicit when_any_results_homogeneous_state(std::size_t count)
        : core_(count)
    {
    }

    void record_error(std::error_code ec)
    {
        std::lock_guard lk(failure_mu_);
        last_error_ = ec;
        last_exception_ = nullptr;
    }

    void record_exception(std::exception_ptr ep)
    {
        std::lock_guard lk(failure_mu_);
        last_exception_ = ep;
        last_error_ = {};
    }
};

/** Specialization for void `results` children (no payload storage). */
template<>
struct when_any_results_homogeneous_state<std::tuple<>>
{
    when_any_core core_;

    std::mutex failure_mu_;
    std::error_code last_error_;
    std::exception_ptr last_exception_;

    explicit when_any_results_homogeneous_state(std::size_t count)
        : core_(count)
    {
    }

    void record_error(std::error_code ec)
    {
        std::lock_guard lk(failure_mu_);
        last_error_ = ec;
        last_exception_ = nullptr;
    }

    void record_exception(std::exception_ptr ep)
    {
        std::lock_guard lk(failure_mu_);
        last_exception_ = ep;
        last_error_ = {};
    }
};

/** Create a `results`-aware runner for homogeneous when_any (range path).

    Only tries to win when the child returns !ec.
*/
template<ContextAwaitable Awaitable, typename StateType>
when_any_results_runner<StateType>
make_when_any_results_homogeneous_runner(
    Awaitable* inner, StateType* state, std::size_t index)
{
    // Taken from the join's storage only once running, into a local:
    // a runner destroyed unstarted owns no branch, and one destroyed
    // unfinished destroys it before its promise reports the loss.
    Awaitable a(std::move(*inner));
    auto r = co_await a;
    if(!r)
        co_return;
    auto& result = *r;

    if(!std::get<0>(result))
    {
        if(state->core_.try_win(index))
        {
            using PayloadT = results_payload_t<
                awaitable_result_t<Awaitable>>;
            if constexpr (!std::is_same_v<PayloadT, std::tuple<>>)
            {
                try
                {
                    state->result_.emplace(
                        extract_results_payload(std::move(result)));
                }
                catch(...)
                {
                    state->core_.set_winner_exception(
                        std::current_exception());
                }
            }
        }
    }
    else
    {
        state->record_error(std::get<0>(result));
    }
}

/** Starts all `results`-aware homogeneous runners concurrently. */
template<ContextAwaitableRange Range>
class when_any_results_homogeneous_launcher
{
    using Awaitable = std::ranges::range_value_t<Range>;
    using PayloadT = results_payload_t<awaitable_result_t<Awaitable>>;

    Range* range_;
    when_any_results_homogeneous_state<PayloadT>* state_;

public:
    when_any_results_homogeneous_launcher(
        Range* range,
        when_any_results_homogeneous_state<PayloadT>* state)
        : range_(range)
        , state_(state)
    {
    }

    bool await_ready() const noexcept
    {
        return std::ranges::empty(*range_);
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
                when_any_core::stop_callback_fn{&state_->core_.stop_source_});

            if(caller_env->stop_token.stop_requested())
                state_->core_.stop_source_.request_stop();
        }

        auto token = state_->core_.stop_source_.get_token();

        // Phase 1: Create all runners without dispatching.
        chain_queue pending;
        std::size_t index = 0;
        for(auto&& a : *range_)
        {
            auto runner = make_when_any_results_homogeneous_runner(
                &a, state_, index);

            auto h = runner.release();
            auto& rp = h.promise();
            rp.state_ = state_;
            rp.index_ = index;
            rp.env_ = await_context{caller_env->executor, token,
                caller_env->frame_allocator, &rp.chain_};
            rp.chain_.bind_root(h, rp.env_.frame_allocator);
            rp.chain_.arm_root();

            pending.push(coro_chain::from_address(&rp.chain_));
            ++index;
        }

        // Phase 2: Post all runners. Any may complete synchronously.
        auto ex = caller_env->executor;
        while(auto c = pending.pop())
            ex.post(std::move(c));

        return std::noop_coroutine();
    }

    void await_resume() const noexcept {}
};

} // namespace detail

/** Asynchronously race a range of `results`-returning awaitables (non-void payloads).

    Only a child returning !ec can win. Errors and exceptions do not
    claim winner status. If all children fail, an unspecified one of
    the failures is reported — either an error_code at variant index 0,
    or a child's exception rethrown.

    @par Await-effects

    Takes ownership of the range, creates one wrapper coroutine per
    element, then posts every wrapper to the caller's executor. All
    children therefore run concurrently, each awaited with the caller's
    executor and frame allocator and with a stop token owned by this
    operation.

    Awaiting an empty range throws `std::invalid_argument` before any
    child is started.

    The first child to await-return a zero `ec` claims the win. Claiming
    the win requests stop on the operation's own stop token, which every
    sibling observes through the stop token it was awaited with. A child
    that await-returns a non-zero `ec`, or that exits via an exception,
    does not claim the win and does not request stop. The operation keeps
    waiting for a success. A stop request on the caller's stop token is
    also forwarded to every child.

    The await completes only after every child has finished, regardless of
    whether a win was claimed.

    @par Await-returns
    An object of type
    `std::variant<std::error_code, std::pair<std::size_t, PayloadT>>`,
    where `PayloadT` is the payload of one child's `results`. The
    payload of `results<T>` is `T`. The payload of any other
    `results<Ts...>` is `std::tuple<Ts...>`.

    @li Index 1 holds the winner's position in the input range paired
        with its payload.
    @li Index 0 holds a non-zero `error_code` when no child won, that is,
        when every child failed. It is the `ec` of one of the failed
        children; which one is unspecified.

    A child that succeeds after the win has already been claimed
    contributes nothing: its payload is discarded.

    If no child won and the failure selected for reporting is an
    exception rather than an `ec`, that exception is rethrown instead of
    await-returning. The choice of child is unspecified.

    @par Await-postcondition
    Every child has finished. If at least one child await-returned a zero
    `ec`, the result holds index 1. If producing the winner's payload
    threw, that exception is rethrown. Otherwise the result holds index 0,
    or a failed child's exception is rethrown.

    @par Remarks
    Cancellation follows the stop token of the caller's
    @ref await_context. A canceled child await-returns a non-zero `ec`
    and so cannot win. It does not decide the overall result, which the
    await-postcondition describes.

    @par Thread Safety
    The returned task must be awaited from a single execution context.
    Child awaitables execute concurrently but complete through the caller's
    executor.

    @par Exception Safety
    If extracting or move-constructing the winning payload throws, that
    exception is rethrown. In that case a winner was found, but its
    result could not be produced. If all children fail and the reported
    failure is an exception, that child's exception is rethrown (which
    child is unspecified).

    @throws std::invalid_argument From the await, if the range is empty.

    @note If a branch's coroutine is abandoned before it finishes,
        `when_any` requests stop on the remaining branches. Teardown
        of the branch's execution context is one such case. Once the
        last branch has finished or been abandoned, the awaiting
        parent is abandoned rather than resumed.

    @par Example
    @par !example example_1


    @param awaitables Range of `results`-returning awaitables (must
        not be empty).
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

    @return A task yielding
        `std::variant<std::error_code, std::pair<std::size_t, PayloadT>>`.

    @see @ref ContextAwaitableRange, @ref when_any
*/
template<ContextAwaitableRange R>
    requires detail::is_results_v<
        awaitable_result_t<std::ranges::range_value_t<R>>>
    && (!std::is_same_v<
            detail::results_payload_t<
                awaitable_result_t<std::ranges::range_value_t<R>>>,
            std::tuple<>>)
[[nodiscard]] auto when_any(R&& awaitables)
    -> task<std::variant<std::error_code,
        std::pair<std::size_t,
            detail::results_payload_t<
                awaitable_result_t<std::ranges::range_value_t<R>>>>>>
{
    using Awaitable = std::ranges::range_value_t<R>;
    using PayloadT = detail::results_payload_t<
        awaitable_result_t<Awaitable>>;
    using result_type = std::variant<std::error_code,
        std::pair<std::size_t, PayloadT>>;
    using OwnedRange = detail::owned_range_t<R>;

    auto count = std::ranges::size(awaitables);
    if(count == 0)
        throw std::invalid_argument("when_any requires at least one awaitable");

    OwnedRange owned_awaitables = detail::own_range(std::forward<R>(awaitables));

    detail::when_any_results_homogeneous_state<PayloadT> state(count);

    co_await detail::when_any_results_homogeneous_launcher<OwnedRange>(
        &owned_awaitables, &state);

    // Winner found
    if(state.core_.has_winner_.load(std::memory_order_acquire))
    {
        if(state.core_.winner_exception_)
            std::rethrow_exception(state.core_.winner_exception_);
        co_return result_type{std::in_place_index<1>,
            std::pair{state.core_.winner_index_, std::move(*state.result_)}};
    }

    // No winner — report the recorded failure
    if(state.last_exception_)
        std::rethrow_exception(state.last_exception_);
    co_return result_type{std::in_place_index<0>, state.last_error_};
}

/** Asynchronously race a range of void `results`-returning awaitables.

    Only a child returning !ec can win. Returns the winner's index
    at variant index 1, or error_code at index 0 on all-fail.

    @par Await-effects

    Takes ownership of the range, creates one wrapper coroutine per
    element, then posts every wrapper to the caller's executor. All
    children therefore run concurrently, each awaited with the caller's
    executor and frame allocator and with a stop token owned by this
    operation.

    Awaiting an empty range throws `std::invalid_argument` before any
    child is started.

    The first child to await-return a zero `ec` claims the win. Claiming
    the win requests stop on the operation's own stop token, which every
    sibling observes through the stop token it was awaited with. A child
    that await-returns a non-zero `ec`, or that exits via an exception,
    does not claim the win and does not request stop. The operation keeps
    waiting for a success. A stop request on the caller's stop token is
    also forwarded to every child.

    The await completes only after every child has finished, regardless of
    whether a win was claimed.

    @par Await-returns
    An object of type `std::variant<std::error_code, std::size_t>`.

    @li Index 1 holds the winner's position in the input range. The
        children have no payloads, so nothing else is reported.
    @li Index 0 holds a non-zero `error_code` when no child won, that is,
        when every child failed. It is the `ec` of one of the failed
        children; which one is unspecified.

    If no child won and the failure selected for reporting is an
    exception rather than an `ec`, that exception is rethrown instead of
    await-returning. The choice of child is unspecified.

    @par Await-postcondition
    Every child has finished. The result holds index 1 if at least one
    child await-returned a zero `ec`. Otherwise the result holds index 0,
    or a failed child's exception is rethrown.

    @par Remarks
    Cancellation follows the stop token of the caller's
    @ref await_context. A canceled child await-returns a non-zero `ec`
    and so cannot win. It does not decide the overall result, which the
    await-postcondition describes.

    @par Thread Safety
    The returned task must be awaited from a single execution context.
    Child awaitables execute concurrently but complete through the caller's
    executor.

    @par Exception Safety
    If all children fail and the reported failure is an exception,
    that child's exception is rethrown (which child is unspecified).

    @throws std::invalid_argument From the await, if the range is empty.

    @note If a branch's coroutine is abandoned before it finishes,
        `when_any` requests stop on the remaining branches. Teardown
        of the branch's execution context is one such case. Once the
        last branch has finished or been abandoned, the awaiting
        parent is abandoned rather than resumed.

    @par Example
    @par !example example_2


    @param awaitables Range of `results<>`-returning awaitables (must
        not be empty).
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

    @return A task yielding `std::variant<std::error_code, std::size_t>`.

    @see @ref ContextAwaitableRange, @ref when_any
*/
template<ContextAwaitableRange R>
    requires detail::is_results_v<
        awaitable_result_t<std::ranges::range_value_t<R>>>
    && std::is_same_v<
            detail::results_payload_t<
                awaitable_result_t<std::ranges::range_value_t<R>>>,
            std::tuple<>>
[[nodiscard]] auto when_any(R&& awaitables)
    -> task<std::variant<std::error_code, std::size_t>>
{
    using OwnedRange = detail::owned_range_t<R>;
    using result_type = std::variant<std::error_code, std::size_t>;

    auto count = std::ranges::size(awaitables);
    if(count == 0)
        throw std::invalid_argument("when_any requires at least one awaitable");

    OwnedRange owned_awaitables = detail::own_range(std::forward<R>(awaitables));

    detail::when_any_results_homogeneous_state<std::tuple<>> state(count);

    co_await detail::when_any_results_homogeneous_launcher<OwnedRange>(
        &owned_awaitables, &state);

    // Winner found
    if(state.core_.has_winner_.load(std::memory_order_acquire))
    {
        if(state.core_.winner_exception_)
            std::rethrow_exception(state.core_.winner_exception_);
        co_return result_type{std::in_place_index<1>,
            state.core_.winner_index_};
    }

    // No winner — report the recorded failure
    if(state.last_exception_)
        std::rethrow_exception(state.last_exception_);
    co_return result_type{std::in_place_index<0>, state.last_error_};
}

/** Asynchronously race `results`-returning awaitables, selecting the first success.

    Overload selected when all children return results<Ts...>.
    Only a child returning !ec can win. Errors and exceptions do
    not claim winner status.

    @par Await-effects

    Creates and posts one wrapper coroutine per argument to the caller's
    executor, in argument order. All children therefore run concurrently,
    each awaited with the caller's executor and frame allocator and with
    a stop token owned by this operation. The overload requires at least
    one awaitable, so there is no empty case.

    The first child to await-return a zero `ec` claims the win. Claiming
    the win requests stop on the operation's own stop token, which every
    sibling observes through the stop token it was awaited with. A child
    that await-returns a non-zero `ec`, or that exits via an exception,
    does not claim the win and does not request stop. The operation keeps
    waiting for a success. A stop request on the caller's stop token is
    also forwarded to every child.

    The await completes only after every child has finished, regardless of
    whether a win was claimed.

    @par Await-returns
    An object of type `std::variant<std::error_code, P1, ..., Pn>`, where
    `Pi` is the payload of the i-th child's `results`. The payload of
    `results<T>` is `T`. The payload of any other `results<Ts...>` is
    `std::tuple<Ts...>`.

    @li Index i+1 identifies the i-th argument as the winner and holds
        its payload.
    @li Index 0 holds a non-zero `error_code` when no child won, that is,
        when every child failed. It is the `ec` of one of the failed
        children; which one is unspecified.

    A child that succeeds after the win has already been claimed
    contributes nothing: its payload is discarded.

    If no child won and the failure selected for reporting is an
    exception rather than an `ec`, that exception is rethrown instead of
    await-returning. The choice of child is unspecified.

    @par Await-postcondition
    Every child has finished. If at least one child await-returned a zero
    `ec`, the result holds the index of the winning child. If producing
    the winner's payload threw, that exception is rethrown. Otherwise the
    result holds index 0, or a failed child's exception is rethrown.

    @par Remarks
    Cancellation follows the stop token of the caller's
    @ref await_context. A canceled child await-returns a non-zero `ec`
    and so cannot win. It does not decide the overall result, which the
    await-postcondition describes.

    @par Thread Safety
    The returned task must be awaited from a single execution context.
    Child awaitables execute concurrently but complete through the caller's
    executor.

    @par Exception Safety
    If extracting or constructing the winning payload throws, that
    exception is rethrown. In that case a winner was found, but its
    result could not be produced. If all children fail and the reported
    failure is an exception, that child's exception is rethrown (which
    child is unspecified).

    @note A failing child does not cancel its siblings. `when_any`
        keeps waiting until a child succeeds; the await completes
        after every child has finished. To make a benign error (e.g.
        `cond::canceled`) count as a win, wrap the child to translate
        the error into success.

    @note If a branch's coroutine is abandoned before it finishes,
        `when_any` requests stop on the remaining branches. Teardown
        of the branch's execution context is one such case. Once the
        last branch has finished or been abandoned, the awaiting
        parent is abandoned rather than resumed.

    @par Example
    @par !example example_3

    @param as The awaitables to race. Each must satisfy @ref
        ContextAwaitable. The arguments are consumed when `when_any`
        is called, not when the returned task is awaited.

    @return A task yielding `std::variant<std::error_code, P1, ..., Pn>`.

    @see @ref ContextAwaitable, @ref when_all
*/
template<ContextAwaitable... As>
    requires (sizeof...(As) > 0)
          && detail::all_results_awaitables<As...>
[[nodiscard]] auto when_any(As... as)
    -> task<std::variant<
        std::error_code,
        detail::results_payload_t<awaitable_result_t<As>>...>>
{
    using result_type = std::variant<
        std::error_code,
        detail::results_payload_t<awaitable_result_t<As>>...>;

    detail::when_any_results_state<
        detail::results_payload_t<awaitable_result_t<As>>...> state;
    std::tuple<As...> awaitable_tuple(std::move(as)...);

    co_await detail::when_any_results_launcher<As...>(
        &awaitable_tuple, &state);

    // Winner found: return their result
    if(state.result_.has_value())
        co_return std::move(*state.result_);

    // Winner claimed but payload construction failed
    if(state.core_.winner_exception_)
        std::rethrow_exception(state.core_.winner_exception_);

    // No winner — report the recorded failure
    if(state.last_exception_)
        std::rethrow_exception(state.last_exception_);
    co_return result_type{std::in_place_index<0>, state.last_error_};
}

} // namespace capy
} // namespace boost

#endif
