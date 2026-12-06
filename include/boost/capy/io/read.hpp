//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_IO_READ_HPP
#define BOOST_CAPY_IO_READ_HPP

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

/** Asynchronously read data from a stream until the buffer sequence is full.

    @par Effects when awaited

    Reads data from `stream` via awaiting `stream.read_some` repeatedly
    until:

    @li either the entire buffer sequence `buffers` is filled,
    @li or an I/O error (including EOF or cancellation) occurs on `stream.read_some`.

    If `buffer_size(buffers) == 0` then `stream.read_some` is not
    awaited; the operation succeeds with `n == 0`.

    @par Result when awaited
    An object of type `results<std::size_t>` destructuring as `[ec, n]`.

    Upon an error, `n` represents the number of bytes read so far,
    inclusive of the last partial read.

    Error reporting:

    @li The first error reported from awaiting `stream.read_some`
        while `buffers` is not yet filled. An error (including EOF)
        that accompanies the read which fills `buffers` is not
        reported: a completed transfer is a success.

    Notable conditions:

    @li `cond::canceled`: the operation was canceled.
    @li `cond::eof`: the stream reached its end before `buffers` was
        filled.

    @par Postconditions when awaited
    If `n == buffer_size(buffers)` the transfer completed and `ec` is
    success; otherwise `ec` is set.

    @par Remarks
    Cancellation follows the stop token of the caller's
    @ref await_context.

    @par Exception Safety
    Calling `read` allocates the coroutine frame, which throws if the
    frame allocator fails. Awaiting the task rethrows any exception
    thrown by awaiting `stream.read_some`.

    @par Example

    @par !example example


    @param stream The stream to read from. If the lifetime of `stream` ends
    before the coroutine finishes, the behavior is undefined.

    @param buffers The buffer sequence to fill. Taken by value; the
    underlying memory regions referenced by `buffers` must remain valid
    until the coroutine finishes.

    @return A task yielding `results<std::size_t>` whose second element
    is the number of bytes read.

    @see @ref ReadStream, @ref MutableBufferSequence
*/
template <typename S, typename MB>
  requires ReadStream<S> && MutableBufferSequence<MB>
auto
read(S& stream, MB buffers) ->
        task<results<std::size_t>>
{
    detail::consuming_buffers consuming(buffers);
    std::size_t const total_size = buffer_size(buffers);
    std::size_t total_read = 0;

    while(total_read < total_size)
    {
        auto [ec, n] = co_await stream.read_some(consuming.data());
        BOOST_CAPY_ASSERT(ec || n > 0);
        BOOST_CAPY_ASSERT(n <= total_size - total_read);
        consuming.consume(n);
        total_read += n;
        // An error that still completed the transfer is a success:
        // report it only when the buffer was not filled.
        if(ec && total_read < total_size)
            co_return {ec, total_read};
    }

    co_return {std::error_code(), total_read};
}

} // namespace capy
} // namespace boost

#endif
