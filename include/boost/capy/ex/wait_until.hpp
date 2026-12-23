//
// Copyright (c) 2025 Ruben Perez Hidalgo (rubenperez038 at gmail dot com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_EX_WAIT_UNTIL_HPP
#define BOOST_CAPY_EX_WAIT_UNTIL_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/ex/async_condition.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>

#include <concepts>

// TODO: this is not currently part of Capy, but should be proposed
// alongside async_condition.
// TODO: this is unreviewed LLM code. Once we agree on direction, it needs a
// lot of trimming.

/*  wait_until implementation notes
    ==================================

    This is the predicate loop from the async_condition class docs,
    packaged so callers cannot get it wrong. The two caller obligations
    async_condition documents are exactly the two mistakes this removes:
    forgetting to re-test after a wakeup, and letting something suspend
    between the test and the wait.

    Why a coroutine, and not an awaiter
    -----------------------------------
    A single awaiter cannot do this. Re-testing the predicate has to
    happen on the resumption path, and an awaiter's only resumption hook
    is await_resume, which cannot suspend again. Looping needs a second
    co_await, and a second co_await needs a frame. So wait_until costs
    one coroutine frame, taken from the caller's frame allocator, where
    async_condition::wait() costs nothing. That is the whole price, and
    it is why wait() stays the primitive and this stays a helper.

    Awaiting a task is symmetric transfer (task::await_suspend returns
    the task's handle), not a post, so nothing else runs between the
    caller reaching the co_await and the first pred() call, nor between
    a false pred() and cv.wait() linking the waiter. The obligation the
    class docs state is therefore met by construction.

    The predicate is taken by value
    -------------------------------
    A coroutine parameter taken by reference dangles as soon as the task
    outlives the full-expression that created it, which it does whenever
    the caller stores it instead of awaiting it immediately. Taking it
    by value follows when_all/when_any, which own their arguments for
    the same reason. The condition variable stays a reference: it has to
    outlive the wait anyway, and ~async_condition already cancels
    waiters that are still parked.

    Naming
    ------
    Worth settling before this is proposed: std::condition_variable
    spells this wait(lock, pred), and reserves wait_until for the
    deadline overload. A reviewer will read wait_until as "wait until a
    time point". The name here follows the @ref async_condition docs,
    which already pointed at wait_until; if the timed overload is ever
    added, one of the two has to move.
*/

namespace boost {
namespace capy {

/** Waits until a predicate holds, re-testing it after every notification.

    Tests `pred`, and if it is already satisfied completes without
    waiting. Otherwise it waits on `cv` and re-tests after each wakeup,
    repeating until `pred` returns `true` or the wait is canceled.

    This is the loop from the @ref async_condition documentation, and
    using it in place of a hand-written one discharges both of that
    class's caller obligations: the predicate is re-tested after every
    wakeup, and nothing suspends between the test and the wait.

    @code
    async_condition cv;
    std::deque<message> queue;

    // producer
    queue.push_back(std::move(m));
    cv.notify_one();

    // consumer
    auto [ec] = co_await wait_until(cv, [&] { return !queue.empty(); });
    if(ec)
        co_return;  // canceled
    auto m = std::move(queue.front());
    queue.pop_front();
    @endcode

    @par Spurious Wakeups

    A notification means the state may have changed, never that it has.
    `pred` is therefore called once before the first wait and once after
    every wakeup, and may be called many times for a single
    notification, or for none.

    @par Cancellation

    A stop request on the awaiting coroutine's token completes the wait
    with `error::canceled`, leaving `pred` unsatisfied. The token is
    consulted only while waiting: if `pred` already holds, the call
    completes successfully even if a stop has been requested, because
    there is nothing left to wait for.

    @par Allocation

    Unlike @ref async_condition::wait, this allocates one coroutine
    frame from the caller's frame allocator. See the implementation
    notes for why a loop cannot avoid it.

    @par Exceptions

    An exception thrown by `pred` propagates out of the `co_await`,
    leaving the waiter unqueued.

    @par Thread Safety

    As for @ref async_condition: single-threaded use on one executor, or
    on a @ref strand over a multi-threaded one. `pred` runs on that
    executor, in the awaiting coroutine's context.

    @tparam Predicate A callable invocable as an lvalue with no
    arguments, returning something contextually convertible to `bool`.

    @param cv The condition variable to wait on. It must outlive the
    wait, unless its destructor runs while this is suspended, which
    completes the wait with `error::canceled`.

    @param pred The condition being waited for. It is stored by value
    and invoked as an lvalue, so a mutable callable keeps its state
    across wakeups.

    @return An awaitable that await-returns `(error_code)`: empty once
    `pred` holds, or `error::canceled` if the wait was canceled or `cv`
    was destroyed.

    @see @ref async_condition, @ref async_event
*/
template<class Predicate>
    requires std::predicate<Predicate&>
[[nodiscard]] task<results<>>
wait_until(async_condition& cv, Predicate pred)
{
    while(! pred())
    {
        if (auto [ec] = co_await cv.wait(); ec)
            co_return {ec};
    }
    co_return {};
}

}  // namespace capy
}  // namespace boost

#endif
