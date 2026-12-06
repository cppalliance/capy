//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_WRITE_HPP
#define BOOST_CAPY_WRITE_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/cond.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/buffers.hpp>
#include <boost/capy/detail/consuming_buffers.hpp>
#include <boost/capy/concept/write_stream.hpp>
#include <system_error>

#include <cstddef>

namespace boost {
namespace capy {

/** Asynchronously write an entire buffer sequence to a stream.

    @par Await-effects

    Writes the contents of `buffers` to `stream` via awaiting
    `stream.write_some` with consecutive portions of data from `buffers`
    until:

    @li either the full content of `buffers` is processed,
    @li or a contingency in `stream.write_some` occurs.

    If `buffer_size(buffers) == 0` then no awaiting `stream.write_some`
    is performed. This is not a contingency.


    @par Await-returns

    An object of type `results<std::size_t>` destructuring as `[ec, n]`.

    Upon a contingency, `n` represents the number of bytes written
    so far.

    Contingencies:

    @li The first contingency reported from awaiting `stream.write_some`
    while not all bytes have been written. A contingency that accompanies
    the write which transfers the last bytes is not reported: a completed
    transfer is a success.

    Notable conditions:

    @li `cond::canceled`: the operation was canceled.
    @li `std::errc::broken_pipe`: the peer closed the connection.


    @par Await-postcondition

    If `n == buffer_size(buffers)` the transfer completed and `ec` is
    success; otherwise `ec` is set.

    @par Remarks

    Cancellation follows the stop token of the caller's
    @ref await_context.

    @par Exception Safety
    Calling `write` allocates the coroutine frame, which throws if the
    frame allocator fails. Awaiting the task rethrows any exception
    thrown by awaiting `stream.write_some`.

    @par Example

    @par !example example


    @param stream The stream to write to. If the lifetime of `stream` ends
    before the coroutine finishes, the behavior is undefined.

    @param buffers The buffer sequence to write. If the lifetime of the
    buffer sequence represented by `buffers` ends before the coroutine
    finishes, the behavior is undefined.

    @return A task yielding `results<std::size_t>` whose second element
    is the number of bytes written.

    @see @ref WriteStream, @ref ConstBufferSequence, @ref ContextAwaitable, @ref results, @ref cond
*/
template <WriteStream S, ConstBufferSequence CB>
auto write(S& stream, CB buffers) -> task<results<std::size_t>>
{
    detail::consuming_buffers consuming(buffers);
    std::size_t const total_size = buffer_size(buffers);
    std::size_t total_written = 0;

    while(total_written < total_size)
    {
        auto [ec, n] = co_await stream.write_some(consuming.data());
        BOOST_CAPY_ASSERT(ec || n > 0);
        BOOST_CAPY_ASSERT(n <= total_size - total_written);
        consuming.consume(n);
        total_written += n;
        // A contingency that still completed the transfer is a success:
        // report it only when not all bytes were written.
        if(ec && total_written < total_size)
            co_return {ec, total_written};
    }

    co_return {std::error_code(), total_written};
}

} // namespace capy
} // namespace boost

#endif
