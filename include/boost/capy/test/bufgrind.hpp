//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_TEST_BUFGRIND_HPP
#define BOOST_CAPY_TEST_BUFGRIND_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/buffers.hpp>
#include <boost/capy/detail/slice_of.hpp>
#include <coroutine>
#include <boost/capy/ex/await_context.hpp>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <type_traits>
#include <utility>

namespace boost {
namespace capy {
namespace test {

/** Iterates split points of a buffer sequence into two adjacent halves.

    This class iterates through all possible ways to split a buffer
    sequence into two parts (b1, b2) where concatenating them yields
    the original sequence. It uses an async-generator-like pattern
    that allows `co_await` between iterations.

    The split type automatically preserves mutability: passing a
    `MutableBufferSequence` yields halves that model
    @ref MutableBufferSequence, while passing a `ConstBufferSequence`
    yields halves that model @ref ConstBufferSequence. A single buffer
    splits into two `mutable_buffer` or `const_buffer` values; any other
    sequence splits into two borrowed views. Either way each half can be
    passed directly to `read_some`, `write_some`, `buffer_size`, etc.

    The grinder holds a reference to the buffer sequence. The sequence
    must outlive the grinder. For a sequence that is not a single
    buffer, each half borrows the sequence, so the halves must not
    outlive it either.

    @par Thread Safety
    Not thread-safe.

    @par Example
    @par !example example_1


    @par Mutable Buffer Example
    @par !example example_2


    @par Step Size Example
    @par !example example_3

*/
template<ConstBufferSequence BS>
class bufgrind
{
    BS const& bs_;
    std::size_t size_;
    std::size_t step_;
    std::size_t pos_ = 0;
    bool done_ = false;

public:
    /// Names the buffer-sequence type of each half.
    using slice_type = std::conditional_t<
        ConstBuffer<BS>,
        buffer_type<BS>,
        detail::slice_of<BS>>;

    /// Pairs the two `slice_type` halves that @ref next yields together.
    using split_type = std::pair<slice_type, slice_type>;

private:
    static slice_type
    slice(
        BS const& bs,
        std::size_t offset,
        std::size_t length =
            (std::numeric_limits<std::size_t>::max)()) noexcept
    {
        if constexpr (ConstBuffer<BS>)
        {
            slice_type b = bs;
            b += offset;
            if(length < b.size())
                b = slice_type(b.data(), length);
            return b;
        }
        else
        {
            return slice_type(bs, offset, length);
        }
    }

public:

    /** Construct a buffer grinder.

        @param bs The buffer sequence to iterate over. The grinder
        keeps a reference to it, so passing a temporary leaves the
        grinder dangling.

        @param step The number of bytes to advance on each call to
        @ref next. A value of 0 is treated as 1. The final split
        at `buffer_size( bs )` is always included regardless of
        step alignment.
    */
    explicit
    bufgrind(
        BS const& bs,
        std::size_t step = 1) noexcept
        : bs_(bs)
        , size_(buffer_size(bs))
        , step_(step > 0 ? step : 1)
    {
    }

    /** Check if more split points remain.

        @return `true` if @ref next can be called, `false` otherwise.
    */
    explicit operator bool() const noexcept
    {
        return !done_;
    }

    /** Computes the current split synchronously, so awaiting it never suspends the caller.
    */
    struct [[nodiscard]] next_awaitable
    {
        /// The grinder that produced this awaitable.
        bufgrind* self_;

        /** Check whether the awaitable is ready.

            @return `true` always; the split is available without suspending.
        */
        bool await_ready() const noexcept { return true; }

        /** Resume the caller inline without suspending.

            @param h The awaiting coroutine handle.

            @return @p h, so the caller resumes immediately.
        */
        std::coroutine_handle<> await_suspend(std::coroutine_handle<> h, await_context const*) const noexcept { return h; }

        /** Return the current split and advance to the next.

            @return The `(b1, b2)` split at the current position.
        */
        split_type
        await_resume()
        {
            BOOST_CAPY_ASSERT(!self_->done_);
            split_type result{
                slice(self_->bs_, 0, self_->pos_),
                slice(self_->bs_, self_->pos_)
            };
            if(self_->size_ - self_->pos_ > self_->step_)
                self_->pos_ += self_->step_;
            else if(self_->pos_ < self_->size_)
                self_->pos_ = self_->size_;
            else
                self_->done_ = true;
            return result;
        }
    };

    /** Return the next split point.

        Returns an awaitable that yields the current (b1, b2) pair
        and advances to the next split point.

        @pre `static_cast<bool>( *this )` is `true`.

        @return An awaitable that await-returns `split_type`.
    */
    next_awaitable
    next() noexcept
    {
        return {this};
    }
};

} // test
} // capy
} // boost

#endif
