//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_TEST_STREAM_HPP
#define BOOST_CAPY_TEST_STREAM_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/buffers.hpp>
#include <boost/capy/buffers/buffer_copy.hpp>
#include <boost/capy/buffers/make_buffer.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <coroutine>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/error.hpp>
#include <boost/capy/io/read.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/test/fuse.hpp>
#include <boost/capy/test/run_blocking.hpp>

#include <atomic>
#include <cstddef>
#include <memory>
#include <new>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>

namespace boost {
namespace capy {
namespace test {

/** Suspends a reader until its paired end writes, or the shared fuse injects an error.

    Streams are created in pairs via @ref make_stream_pair.
    Data written to one end becomes available for reading on
    the other. If no data is available when @ref read_some
    is called, the calling coroutine suspends until the peer
    calls @ref write_some. The shared @ref fuse enables error
    injection at controlled points in both directions.

    When the fuse injects an error or throws on one end, the
    pair is automatically closed. Any suspended reader on
    either end is resumed with `error::eof`, and subsequent
    operations on both ends return `error::eof`. Calling
    @ref close on one end signals eof to the peer's reads
    after draining any buffered data, while the peer may
    still write.

    @par Thread Safety
    Single-threaded only. Both ends of the pair must be
    accessed from the same thread. Concurrent access is
    undefined behavior. The exception is a stop request on the
    stop token of a suspended read. That request may come from
    another thread, and the read resumes through its executor.

    @par Example
    @par !example example


    @see @ref make_stream_pair, @ref fuse
*/
class stream
{
    // Single-threaded only. No concurrent access to either
    // end of the pair. Both streams and all operations must
    // run on the same thread.

    struct half
    {
        std::string buf;
        std::size_t max_read_size = std::size_t(-1);
        coro_chain* pending_chain_ = nullptr;
        executor_ref pending_ex;
        // Points at the suspended reader's claim flag (owned by the
        // read awaitable). Lets a peer wake coordinate with a stop
        // callback so the parked read is resumed exactly once.
        std::atomic<bool>* pending_claimed = nullptr;
        bool eof = false;
    };

    struct state
    {
        fuse f;
        bool closed = false;
        half sides[2];

        explicit state(fuse f_) noexcept
            : f(std::move(f_))
        {
        }

        // Resume a suspended reader on this side, if any. Claims the
        // reader's atomic so it is never double-resumed by a racing
        // stop callback; the loser of the race skips the post.
        static void wake(half& side)
        {
            auto* c = std::exchange(side.pending_chain_, nullptr);
            if(! c)
                return;
            auto ex = std::exchange(side.pending_ex, {});
            auto* claimed = std::exchange(side.pending_claimed, nullptr);
            if(! claimed ||
                ! claimed->exchange(true, std::memory_order_acq_rel))
            {
                ex.post(std::move(*c));
            }
        }

        // Set closed and resume any suspended readers
        // with eof on both sides.
        void close()
        {
            closed = true;
            for(auto& side : sides)
                wake(side);
        }
    };

    // Wraps the maybe_fail() call. If the guard is
    // not disarmed before destruction (fuse returned
    // an error, or threw an exception), closes both
    // ends so any suspended peer gets eof.
    struct close_guard
    {
        state* st;
        bool armed = true;
        void disarm() noexcept { armed = false; }
        ~close_guard() { if(armed) st->close(); }
    };

    std::shared_ptr<state> state_;
    int index_;

    stream(
        std::shared_ptr<state> sp,
        int index) noexcept
        : state_(std::move(sp))
        , index_(index)
    {
    }

    friend std::pair<stream, stream>
    make_stream_pair(fuse);

public:
    /** Copy construction is disabled; a stream end is move-only.

        @param other The stream end that would be copied.
    */
    stream(stream const& other) = delete;

    /** Copy assignment is disabled; a stream end is move-only.

        @param other The stream end that would be assigned from.

        @return A reference to `*this`.
    */
    stream& operator=(stream const& other) = delete;

    /** Construct by moving from another stream end.

        @param other The stream end to move from.
    */
    stream(stream&& other) = default;

    /** Assign by moving from another stream end.

        @param other The stream end to move from.

        @return A reference to `*this`.
    */
    stream& operator=(stream&& other) = default;

    /// Destroy the stream end, signalling end-of-stream to the peer.
    ~stream()
    {
        if(state_)
        {
            int peer = 1 - index_;
            auto& side = state_->sides[peer];
            side.eof = true;
            state::wake(side);
        }
    }

    /** Signal end-of-stream to the peer.

        Marks the peer's read direction as closed.
        If the peer is suspended in @ref read_some,
        it is resumed. The peer drains any buffered
        data before receiving `error::eof`. Writes
        from the peer are unaffected.
    */
    void
    close()
    {
        int peer = 1 - index_;
        auto& side = state_->sides[peer];
        side.eof = true;
        state::wake(side);
    }

    /** Set the maximum bytes returned per read.

        Limits how many bytes @ref read_some returns in
        a single call, simulating chunked network delivery.
        A value of 0 is treated as 1. The default is unlimited.

        @param n Maximum bytes per read.
    */
    void
    set_max_read_size(std::size_t n) noexcept
    {
        state_->sides[index_].max_read_size = n > 0 ? n : 1;
    }

    /** Asynchronously read data from the stream.

        Transfers up to `buffer_size(buffers)` bytes from
        data written by the peer. If no data is available,
        the calling coroutine suspends until the peer calls
        @ref write_some. Before transferring data, the attached
        @ref fuse is consulted to possibly inject an error.
        If the fuse fires, the pair is automatically closed.
        If the stream is closed, returns `error::eof`.
        The returned `std::size_t` is the number of bytes
        transferred.

        The fuse is not consulted for an empty buffer sequence, a
        canceled read, a closed pair, or a read after the peer
        called @ref close.

        @par Cancellation
        Cancellation applies only to a read that would otherwise suspend.
        If no data is available and the environment's stop token is
        requested, before or during the wait, the read resumes with
        `error::canceled`. A read that can complete immediately from
        buffered data is unaffected by the stop token.

        @par Exception Safety
        Injected I/O conditions are reported via the `error_code`
        component of the result. Throws `std::system_error` when the
        attached @ref fuse is in exception mode and reaches its failure
        point. The pair is closed before the exception propagates.

        @throws std::system_error When the attached @ref fuse is in
        exception mode and reaches its failure point.

        @param buffers The mutable buffer sequence to receive data.

        @return An awaitable that completes with `(error_code, std::size_t)`.

        @see @ref fuse, @ref close
    */
    template<MutableBufferSequence MB>
    auto
    read_some(MB buffers)
    {
        // The read suspends when no data is available, parking its
        // continuation on the side until the peer writes/closes. To
        // support cancellation it follows the same pattern as
        // async_waker::wait_awaiter: a stop callback claims the resume
        // (racing the peer wake via an atomic) and posts the continuation
        // through the executor. Because it owns a std::atomic and a
        // std::stop_callback, the awaitable needs explicit move and
        // destruction (the task promise moves it into its
        // context_awaiter before awaiting).
        struct [[nodiscard]] awaitable
        {
            std::shared_ptr<state> st_;
            int index_;
            MB buffers_;

            // Declared before stop_cb_buf_: the stop callback reads
            // these, so they must outlive a blocking stop_cb_ destructor.
            coro_chain chain_;
            executor_ref ex_;
            half* side_ = nullptr;
            std::atomic<bool> claimed_{false};
            bool canceled_ = false;
            bool stop_cb_active_ = false;

            struct cancel_fn
            {
                awaitable* self_;

                void operator()() const noexcept
                {
                    if(! self_->claimed_.exchange(
                        true, std::memory_order_acq_rel))
                    {
                        self_->canceled_ = true;
                        self_->ex_.post(std::move(self_->chain_));
                    }
                }
            };

            using stop_cb_t = std::stop_callback<cancel_fn>;

            // Declared last: its destructor may block while the callback
            // accesses the members above. A union gives correct alignment
            // for stop_cb_t without an alignas specifier, which avoids
            // MSVC's C4324 padding warning on this function-local class
            // (the member-level pragma used by async_waker::wait_awaiter
            // does not suppress it here). Lifetime is managed manually:
            // placement new in await_suspend, explicit destruction once done.
            union { stop_cb_t stop_cb_; };

            awaitable(
                std::shared_ptr<state> st,
                int index,
                MB buffers)
                noexcept(std::is_nothrow_move_constructible_v<MB>)
                : st_(std::move(st))
                , index_(index)
                , buffers_(std::move(buffers))
            {
            }

            /// @pre Not yet awaited (no active stop callback).
            awaitable(awaitable&& o)
                noexcept(std::is_nothrow_move_constructible_v<MB>)
                : st_(std::move(o.st_))
                , index_(o.index_)
                , buffers_(std::move(o.buffers_))
                , chain_(std::move(o.chain_))
                , ex_(o.ex_)
                , side_(o.side_)
                , claimed_(o.claimed_.load(std::memory_order_relaxed))
                , canceled_(o.canceled_)
                , stop_cb_active_(std::exchange(o.stop_cb_active_, false))
            {
            }

            ~awaitable()
            {
                if(stop_cb_active_)
                    std::launder(&stop_cb_)->~stop_cb_t();
                // Unlink from the side if still parked (e.g. the
                // coroutine was destroyed while suspended), so a later
                // peer wake does not dereference a freed claim flag.
                if(side_ && side_->pending_claimed == &claimed_)
                {
                    side_->pending_chain_ = nullptr;
                    side_->pending_ex = {};
                    side_->pending_claimed = nullptr;
                }
                std::ignore = chain_.release_handle();
            }

            awaitable(awaitable const&) = delete;
            awaitable& operator=(awaitable const&) = delete;
            awaitable& operator=(awaitable&&) = delete;

            bool await_ready() const noexcept
            {
                if(buffers_empty(buffers_))
                    return true;
                auto* st = st_.get();
                auto& side = st->sides[index_];
                return st->closed || side.eof ||
                    !side.buf.empty();
            }

            bool await_suspend(
                std::coroutine_handle<> h,
                await_context const* env) noexcept
            {
                // A callback registered after stop was requested would
                // fire inline and post this coroutine, which could then be
                // resumed and finished before the registration returns.
                if(env->stop_token.stop_requested())
                {
                    canceled_ = true;
                    return false;
                }
                auto& side = st_->sides[index_];
                BOOST_CAPY_ASSERT(!side.pending_chain_);
                chain_ = env->park(h);
                ex_ = env->executor;
                side_ = &side;
                side.pending_chain_ = &chain_;
                side.pending_ex = env->executor;
                side.pending_claimed = &claimed_;

                stop_cb_active_ = true;
                ::new(static_cast<void*>(&stop_cb_)) stop_cb_t(
                    env->stop_token, cancel_fn{this});

                return true;
            }

            [[nodiscard]] results<std::size_t>
            await_resume()
            {
                if(stop_cb_active_)
                {
                    std::launder(&stop_cb_)->~stop_cb_t();
                    stop_cb_active_ = false;
                }

                if(buffers_empty(buffers_))
                    return {std::error_code(), 0};

                if(canceled_)
                {
                    // The stop callback posted us but left the side
                    // untouched; unlink if a peer wake has not already.
                    if(side_ && side_->pending_claimed == &claimed_)
                    {
                        side_->pending_chain_ = nullptr;
                        side_->pending_ex = {};
                        side_->pending_claimed = nullptr;
                    }
                    return {error::canceled, 0};
                }

                auto* st = st_.get();
                auto& side = st->sides[index_];

                if(st->closed)
                    return {error::eof, 0};

                if(side.eof && side.buf.empty())
                    return {error::eof, 0};

                if(!side.eof)
                {
                    close_guard g{st};
                    auto ec = st->f.maybe_fail();
                    if(ec)
                        return {ec, 0};
                    g.disarm();
                }

                std::size_t const n = buffer_copy(
                    buffers_, make_buffer(side.buf),
                    side.max_read_size);
                side.buf.erase(0, n);
                return {std::error_code(), n};
            }
        };
        return awaitable{this->state_, this->index_, std::move(buffers)};
    }

    /** Asynchronously write data to the stream.

        Transfers up to `buffer_size(buffers)` bytes to the
        peer's incoming buffer. If the peer is suspended in
        @ref read_some, it is resumed. Before transferring data,
        the attached @ref fuse is consulted to possibly inject
        an error. If the fuse fires, the pair is automatically
        closed. If the stream is closed, returns `error::eof`.
        The returned `std::size_t` is the number of bytes
        transferred.

        The fuse is not consulted for an empty buffer sequence, a
        canceled write, or a closed pair.

        @par Cancellation
        If the environment's stop token is requested, the write
        completes immediately with `error::canceled` and transfers no
        data. An empty buffer sequence is a no-op that completes
        successfully regardless of the stop token.

        @par Exception Safety
        Injected I/O conditions are reported via the `error_code`
        component of the result. Throws `std::system_error` when the
        attached @ref fuse is in exception mode and reaches its failure
        point. The pair is closed before the exception propagates.

        @throws std::system_error When the attached @ref fuse is in
        exception mode and reaches its failure point.

        @param buffers The const buffer sequence containing
            data to write.

        @return An awaitable that completes with `(error_code, std::size_t)`.

        @see @ref fuse, @ref close
    */
    template<ConstBufferSequence CB>
    auto
    write_some(CB buffers)
    {
        struct [[nodiscard]] awaitable
        {
            std::shared_ptr<state> st_;
            int index_;
            CB buffers_;
            bool canceled_ = false;

            bool await_ready() const noexcept { return false; }

            // The write completes synchronously; await_suspend is only
            // used to observe the environment's stop token. Returning
            // false means the coroutine does not actually suspend.
            bool
            await_suspend(
                std::coroutine_handle<>,
                await_context const* env) noexcept
            {
                canceled_ = env->stop_token.stop_requested();
                return false;
            }

            [[nodiscard]] results<std::size_t>
            await_resume()
            {
                std::size_t n = buffer_size(buffers_);
                if(n == 0)
                    return {std::error_code(), 0};

                if(canceled_)
                    return {error::canceled, 0};

                auto* st = st_.get();

                if(st->closed)
                    return {error::eof, 0};

                close_guard g{st};
                auto ec = st->f.maybe_fail();
                if(ec)
                    return {ec, 0};
                g.disarm();

                int peer = 1 - index_;
                auto& side = st->sides[peer];

                std::size_t const old_size = side.buf.size();
                if(n > side.buf.max_size() - old_size)
                    throw std::length_error("stream buffer overflow");
                side.buf.resize(old_size + n);
                buffer_copy(make_buffer(
                    side.buf.data() + old_size, n),
                    buffers_, n);

                state::wake(side);

                return {std::error_code(), n};
            }
        };
        return awaitable{this->state_, this->index_, std::move(buffers)};
    }

    /** Inject data into this stream's peer for reading.

        Appends data directly to the peer's incoming buffer,
        bypassing the fuse. If the peer is suspended in
        @ref read_some, it is resumed. This is test setup,
        not an operation under test.

        @param sv The data to inject.

        @see @ref make_stream_pair
    */
    void
    provide(std::string_view sv)
    {
        int peer = 1 - index_;
        auto& side = state_->sides[peer];
        side.buf.append(sv);
        state::wake(side);
    }

    /** Read from this stream and verify the content.

        Reads exactly `expected.size()` bytes from the stream
        and compares against the expected string. The read goes
        through the normal path including the fuse. The call
        blocks the calling thread until the read completes.

        If the pair is still open and fewer than `expected.size()`
        bytes are buffered, returns `{error::eof, false}` immediately
        without blocking or consulting the fuse.

        The error code is set if a read error occurs, for example
        a fuse injection or end-of-stream. The bool is true if the
        data matches.

        @throws std::system_error When the attached @ref fuse is in
        exception mode and reaches its failure point.

        @param expected The expected content.

        @return A pair of `(error_code, bool)`.

        @see @ref provide
    */
    std::pair<std::error_code, bool>
    expect(std::string_view expected)
    {
        auto& side = state_->sides[index_];
        if(!state_->closed && !side.eof &&
            side.buf.size() < expected.size())
            return {error::eof, false};

        std::error_code result;
        bool match = false;
        run_blocking()([](
            stream& self,
            std::string_view expected,
            std::error_code& result,
            bool& match) -> task<>
        {
            std::string buf(expected.size(), '\0');
            auto [ec, n] = co_await read(
                self, mutable_buffer(
                    buf.data(), buf.size()));
            if(ec)
            {
                result = ec;
                co_return;
            }
            match = (std::string_view(
                buf.data(), n) == expected);
        }(*this, expected, result, match));
        return {result, match};
    }

    /** Return the stream's pending read data.

        Returns a view of the data waiting to be read
        from this stream. This is a direct peek at the
        internal buffer, bypassing the fuse.

        @return A view of the pending data.

        @see @ref provide, @ref expect
    */
    std::string_view
    data() const noexcept
    {
        return state_->sides[index_].buf;
    }
};

/** Create a connected pair of test streams.

    Data written to one stream becomes readable on the other.
    If a coroutine calls @ref stream::read_some when no data
    is available, it suspends until the peer writes. Before
    a read or write transfers data, the @ref fuse is consulted
    to possibly inject an error for testing fault scenarios.
    When the fuse fires, the pair is automatically closed.
    Empty, canceled and closed-pair operations, and reads after
    the peer called @ref stream::close, skip the fuse.

    @param f The fuse used to inject errors during operations.

    @return A pair of connected streams.

    @see @ref stream, @ref fuse
*/
inline std::pair<stream, stream>
make_stream_pair(fuse f = {})
{
    auto sp = std::make_shared<stream::state>(std::move(f));
    return {stream(sp, 0), stream(sp, 1)};
}

} // test
} // capy
} // boost

#endif
