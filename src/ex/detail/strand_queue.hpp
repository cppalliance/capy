//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_SRC_EX_DETAIL_STRAND_QUEUE_HPP
#define BOOST_CAPY_SRC_EX_DETAIL_STRAND_QUEUE_HPP

#include <boost/capy/coro_chain.hpp>
#include <boost/capy/detail/config.hpp>

#include <utility>

namespace boost {
namespace capy {
namespace detail {

/** Single-threaded intrusive FIFO of pending `coro_chain` items.

    Wraps @ref chain_queue for strand batching and withdrawal.
*/
class strand_queue
{
    chain_queue q_;

public:
    using taken_batch = chain_queue;

    strand_queue() = default;
    strand_queue(strand_queue const&) = delete;
    strand_queue& operator=(strand_queue const&) = delete;

    bool
    empty() const noexcept
    {
        return q_.empty();
    }

    void
    push(coro_chain&& c) noexcept
    {
        q_.push(std::move(c));
    }

    coro_chain
    pop_front() noexcept
    {
        return q_.pop();
    }

    taken_batch
    take_all() noexcept
    {
        return std::move(q_);
    }

    static
    void
    dispatch_batch(taken_batch& batch)
    {
        while(auto c = batch.pop())
            c.resume();
    }

    static
    void
    abandon_batch(taken_batch& batch) noexcept
    {
        batch.clear();
    }
};

} // namespace detail
} // namespace capy
} // namespace boost

#endif
