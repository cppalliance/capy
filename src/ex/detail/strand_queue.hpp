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

#include <boost/capy/ex/work.hpp>
#include <boost/capy/detail/config.hpp>

#include <utility>

namespace boost {
namespace capy {
namespace detail {

/** Single-threaded intrusive FIFO of pending `work_item` items.

    Wraps @ref work_queue for strand batching and withdrawal.
*/
class strand_queue
{
    work_queue q_;

public:
    using taken_batch = work_queue;

    strand_queue() = default;
    strand_queue(strand_queue const&) = delete;
    strand_queue& operator=(strand_queue const&) = delete;

    bool
    empty() const noexcept
    {
        return q_.empty();
    }

    void
    push(work_item&& w) noexcept
    {
        q_.push(std::move(w));
    }

    work_item
    pop_front() noexcept
    {
        return q_.pop();
    }

    taken_batch
    take_all() noexcept
    {
        return std::move(q_);
    }

    taken_batch
    take(std::size_t max_n) noexcept
    {
        taken_batch out;
        for(std::size_t i = 0; i < max_n; ++i)
        {
            auto w = q_.pop();
            if(!w)
                break;
            out.push(std::move(w));
        }
        return out;
    }

    static
    std::size_t
    dispatch_batch(taken_batch& batch)
    {
        std::size_t n = 0;
        while(auto w = batch.pop())
        {
            ++n;
            w.resume();
        }
        return n;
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
