//
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_IO_WRITE_AT_LEAST_HPP
#define BOOST_CAPY_IO_WRITE_AT_LEAST_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/cond.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/buffers.hpp>
#include <boost/capy/detail/consuming_buffers.hpp>
#include <boost/capy/concept/write_stream.hpp>

#include <cstddef>
#include <system_error>

namespace boost {
namespace capy {

/** Asynchronously write at least a minimum number of bytes to a stream.

    Extends @ref write with a minimum byte threshold. While @ref write
    transfers exactly `buffer_size(buffers)` bytes, `write_at_least`
    transfers at least `n` bytes. The loop stops as soon as `n` bytes
    have been written, even if `buffers` has not been fully consumed.
    Any bytes beyond `n` that a single `stream.write_some` happens to
    transfer are counted. No further awaiting is performed to write the
    remainder.

    Provided for symmetry with @ref read_at_least.

    @par Effects when awaited

    If `n > buffer_size(buffers)` the request is impossible to satisfy
    and the operation fails immediately with
    `{std::errc::invalid_argument, 0}` without awaiting `stream.write_some`.

    Otherwise writes the contents of `buffers` to `stream` via awaiting
    `stream.write_some` with consecutive portions of data from `buffers`
    until:

    @li either at least `n` bytes have been written,
    @li or an I/O error (including cancellation) occurs on `stream.write_some`.

    If `n == 0` then `stream.write_some` is not awaited; the operation
    succeeds with `count == 0`.

    @par Result when awaited
    An object of type `results<std::size_t>` destructuring as
    `[ec, count]`.

    Upon an error, `count` represents the number of bytes written
    so far.

    Error reporting:

    @li The first error reported from awaiting `stream.write_some`
        while fewer than `n` bytes have been written. An error that
        accompanies the write which reaches `n` is not reported: a
        satisfied request is a success.

    Notable conditions:

    @li `std::errc::invalid_argument`: `n` exceeds
        `buffer_size(buffers)`.
    @li `cond::canceled`: the operation was canceled.
    @li `std::errc::broken_pipe`: the peer closed the connection.

    @par Postconditions when awaited
    On success the returned count is greater than or equal to `n` and
    less than or equal to `buffer_size(buffers)`, and `ec` is success.
    Otherwise `ec` is set.

    @par Remarks
    Cancellation follows the stop token of the caller's
    @ref await_context.

    @par Exception Safety
    Calling `write_at_least` allocates the coroutine frame, which throws
    if the frame allocator fails. Awaiting the task rethrows any
    exception thrown by awaiting `stream.write_some`.

    @par Example

    @par !example example


    @param stream The stream to write to. If the lifetime of `stream` ends
    before the coroutine finishes, the behavior is undefined.

    @param buffers The buffer sequence to write. Taken by value; the
    underlying memory regions referenced by `buffers` must remain valid
    until the coroutine finishes.

    @param n The minimum number of bytes to write. If `n` exceeds
    `buffer_size(buffers)`, the await fails with
    `std::errc::invalid_argument`.

    @return A task yielding `results<std::size_t>` whose second element
    is the number of bytes written.

    @see @ref write, @ref WriteStream, @ref ConstBufferSequence
*/
template <WriteStream S, ConstBufferSequence CB>
auto
write_at_least(S& stream, CB buffers, std::size_t n) -> task<results<std::size_t>>
{
    detail::consuming_buffers consuming(buffers);
    std::size_t const total_size = buffer_size(buffers);

    if(n > total_size)
        co_return {std::make_error_code(std::errc::invalid_argument), 0};

    std::size_t total_written = 0;

    while(total_written < n)
    {
        auto [ec, m] = co_await stream.write_some(consuming.data());
        BOOST_CAPY_ASSERT(ec || m > 0);
        BOOST_CAPY_ASSERT(m <= total_size - total_written);
        consuming.consume(m);
        total_written += m;
        // An error that still satisfied the request is a success:
        // report it only when fewer than n bytes were written.
        if(ec && total_written < n)
            co_return {ec, total_written};
    }

    co_return {std::error_code(), total_written};
}

} // namespace capy
} // namespace boost

#endif
