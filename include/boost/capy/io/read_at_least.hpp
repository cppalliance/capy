//
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_IO_READ_AT_LEAST_HPP
#define BOOST_CAPY_IO_READ_AT_LEAST_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/cond.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/buffers.hpp>
#include <boost/capy/detail/consuming_buffers.hpp>
#include <boost/capy/concept/read_stream.hpp>

#include <cstddef>
#include <system_error>

namespace boost {
namespace capy {

/** Asynchronously read at least a minimum number of bytes from a stream.

    Extends @ref read with a minimum byte threshold. While @ref read
    transfers exactly `buffer_size(buffers)` bytes, `read_at_least`
    transfers at least `n` bytes. The loop stops as soon as `n` bytes
    have been read, even if `buffers` is not yet full. Any bytes beyond
    `n` that a single `stream.read_some` happens to deliver are kept, up
    to the capacity of `buffers`. No further awaiting is performed to
    fill the remainder.

    This is useful when a caller has a required amount of data `n` that
    must be met or exceeded. The subsequent capacity of `buffers` is then
    optional, and filling it should not block.

    @par Effects when awaited

    If `n > buffer_size(buffers)` the request is impossible to satisfy
    and the operation fails immediately with
    `{std::errc::invalid_argument, 0}` without awaiting `stream.read_some`.

    Otherwise reads data from `stream` via awaiting `stream.read_some`
    repeatedly until:

    @li either at least `n` bytes have been read,
    @li or an I/O error (including EOF or cancellation) occurs on `stream.read_some`.

    If `n == 0` then `stream.read_some` is not awaited; the operation
    succeeds with `count == 0`.

    @par Result when awaited
    An object of type `results<std::size_t>` destructuring as
    `[ec, count]`.

    Upon an error, `count` represents the number of bytes read so
    far, inclusive of the last partial read.

    Error reporting:

    @li The first error reported from awaiting `stream.read_some`
        while fewer than `n` bytes have been read. An error (including
        EOF) that accompanies the read which reaches `n` is not
        reported: a satisfied request is a success.

    Notable conditions:

    @li `std::errc::invalid_argument`: `n` exceeds
        `buffer_size(buffers)`.
    @li `cond::canceled`: the operation was canceled.
    @li `cond::eof`: the stream reached its end before `n` bytes were
        read.

    @par Postconditions when awaited
    On success the returned count is greater than or equal to `n` and
    less than or equal to `buffer_size(buffers)`, and `ec` is success.
    Otherwise `ec` is set.

    @par Remarks
    Cancellation follows the stop token of the caller's
    @ref await_context.

    @par Exception Safety
    Calling `read_at_least` allocates the coroutine frame, which throws
    if the frame allocator fails. Awaiting the task rethrows any
    exception thrown by awaiting `stream.read_some`.

    @par Example

    @par !example example


    @param stream The stream to read from. If the lifetime of `stream` ends
    before the coroutine finishes, the behavior is undefined.

    @param buffers The buffer sequence to read into. Taken by value; the
    underlying memory regions referenced by `buffers` must remain valid
    until the coroutine finishes.

    @param n The minimum number of bytes to read. If `n` exceeds
    `buffer_size(buffers)`, the await fails with
    `std::errc::invalid_argument`.

    @return A task yielding `results<std::size_t>` whose second element
    is the number of bytes read.

    @see @ref read, @ref ReadStream, @ref MutableBufferSequence
*/
template <typename S, typename MB>
  requires ReadStream<S> && MutableBufferSequence<MB>
auto
read_at_least(S& stream, MB buffers, std::size_t n) ->
        task<results<std::size_t>>
{
    detail::consuming_buffers consuming(buffers);
    std::size_t const total_size = buffer_size(buffers);

    if(n > total_size)
        co_return {std::make_error_code(std::errc::invalid_argument), 0};

    std::size_t total_read = 0;

    while(total_read < n)
    {
        auto [ec, m] = co_await stream.read_some(consuming.data());
        BOOST_CAPY_ASSERT(ec || m > 0);
        BOOST_CAPY_ASSERT(m <= total_size - total_read);
        consuming.consume(m);
        total_read += m;
        // An error that still satisfied the request is a success:
        // report it only when fewer than n bytes were read.
        if(ec && total_read < n)
            co_return {ec, total_read};
    }

    co_return {std::error_code(), total_read};
}

} // namespace capy
} // namespace boost

#endif
