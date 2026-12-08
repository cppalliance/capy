//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_IO_WRITE_NOW_HPP
#define BOOST_CAPY_IO_WRITE_NOW_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/detail/await_suspend_helper.hpp>
#include <boost/capy/buffers.hpp>
#include <boost/capy/detail/consuming_buffers.hpp>
#include <boost/capy/concept/context_awaitable.hpp>
#include <boost/capy/concept/write_stream.hpp>
#include <coroutine>
#include <boost/capy/ex/frame_allocator.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/results.hpp>

#include <cassert>
#include <cstddef>
#include <cstring>
#include <exception>
#include <new>
#include <optional>
#include <utility>

#ifndef BOOST_CAPY_WRITE_NOW_WORKAROUND
# if defined(__GNUC__) && !defined(__clang__)
#  define BOOST_CAPY_WRITE_NOW_WORKAROUND 1
# else
#  define BOOST_CAPY_WRITE_NOW_WORKAROUND 0
# endif
#endif

namespace boost {
namespace capy {

/** Eagerly writes complete buffer sequences with frame caching.

    This class wraps a @ref WriteStream and provides an `operator()`
    that writes an entire buffer sequence, attempting to complete
    synchronously. If every `write_some` completes without suspending,
    the entire operation finishes in `await_ready` with no coroutine
    suspension.

    The class maintains a one-element coroutine frame cache. After
    the first call, subsequent calls reuse the cached frame memory,
    avoiding repeated allocation for the internal coroutine.

    @pre Only one operation may be alive at a time. A new call to
    `operator()` must not be made until the previous returned awaitable
    has been destroyed.

    Destroying the returned operation object while it is being awaited
    calls `std::terminate`, except while its chain is unwound after
    @ref coro_chain::reset.

    @par Thread Safety
    Distinct objects: Safe.
    Shared objects: Unsafe.

    @note With `BOOST_CAPY_WRITE_NOW_WORKAROUND` (the default on GCC)
    the caller always suspends. When every `write_some` is ready, the
    operation still completes inline without an executor hop.

    @par Example

    @code
    template< WriteStream Stream >
    task<> send_messages( Stream& stream )
    {
        write_now wn( stream );
        auto [ec1, n1] = co_await wn( make_buffer( std::string_view( "hello" ) ) );
        if( ec1 )
            throw std::system_error( ec1 );
        auto [ec2, n2] = co_await wn( make_buffer( std::string_view( "world" ) ) );
        if( ec2 )
            throw std::system_error( ec2 );
    }
    @endcode

    @tparam Stream The stream type, must satisfy @ref WriteStream.

    @see @ref write, @ref WriteStream, @ref ConstBufferSequence
*/
template<class Stream>
    requires WriteStream<Stream>
class write_now
{
    Stream& stream_;
    void* cached_frame_ = nullptr;
    std::size_t cached_size_ = 0;
    bool in_use_ = false;

    // Each frame carries a trailing owner pointer so the static
    // operator delete can tell the cached frame from an uncached one.
    static constexpr std::size_t
    owner_offset(std::size_t size) noexcept
    {
        constexpr std::size_t a = alignof(write_now*);
        return (size + a - 1) & ~(a - 1);
    }

    struct [[nodiscard]] BOOST_CAPY_CORO_AWAIT_ELIDABLE
        op_type
    {
        struct promise_type
        {
            results<std::size_t> result_;
            std::exception_ptr ep_;
            std::coroutine_handle<> cont_{nullptr};
            await_context const* env_ = nullptr;
            bool done_ = false;

            // The awaiting op_type while a parent awaits this frame.
            op_type* owner_ = nullptr;

            op_type get_return_object()
            {
                return op_type{
                    std::coroutine_handle<
                        promise_type>::from_promise(*this)};
            }

            auto initial_suspend() noexcept
            {
#if BOOST_CAPY_WRITE_NOW_WORKAROUND
                struct awaiter
                {
                    promise_type* p_;

                    bool await_ready() const noexcept
                    {
                        return false;
                    }

                    void await_suspend(std::coroutine_handle<>) const noexcept
                    {
                    }

                    void await_resume() const noexcept
                    {
                        if(p_->env_)
                            set_current_frame_allocator(
                                p_->env_->frame_allocator);
                    }
                };
                return awaiter{this};
#else
                return std::suspend_never{};
#endif
            }

            auto final_suspend() noexcept
            {
                struct awaiter
                {
                    promise_type* p_;

                    bool await_ready() const noexcept
                    {
                        return false;
                    }

                    std::coroutine_handle<> await_suspend(std::coroutine_handle<>) const noexcept
                    {
                        p_->done_ = true;
                        if(!p_->cont_)
                            return std::noop_coroutine(); // LCOV_EXCL_LINE unreachable when BOOST_CAPY_WRITE_NOW_WORKAROUND == 1
                        return p_->cont_;
                    }

                    void await_resume() const noexcept {} // LCOV_EXCL_LINE final_suspend awaiter, never resumed
                };
                return awaiter{this};
            }

            void return_value(
                results<std::size_t> r) noexcept
            {
                result_ = r;
            }

            void unhandled_exception() noexcept
            {
                ep_ = std::current_exception();
            }

            std::suspend_always yield_value(int) noexcept
            {
                return {};
            }

            template<class A>
            auto await_transform(A&& a)
            {
                using decayed = std::decay_t<A>;
                if constexpr (ContextAwaitable<decayed>)
                {
                    // Not context_awaiter: an exception from the
                    // stream's await_suspend is the caller's to handle.
                    struct wrapper
                    {
                        decayed inner_;
                        promise_type* p_;

                        bool await_ready()
                        {
                            return inner_.await_ready();
                        }

                        // The inner operation may resume or destroy this
                        // frame on another thread before control returns
                        // here, so the handle must not round-trip through
                        // the frame.
                        auto await_suspend(std::coroutine_handle<> h)
                        {
                            return detail::symmetric_transfer_from(
                                h,
                                detail::call_await_suspend(
                                    &inner_, h,
                                    p_->env_));
                        }

                        decltype(auto) await_resume()
                        {
                            // The resumption may arrive on another thread.
                            set_current_frame_allocator(
                                p_->env_->frame_allocator);
                            return inner_.await_resume();
                        }
                    };
                    return wrapper{
                        std::forward<A>(a), this};
                }
                else
                {
                    return std::forward<A>(a);
                }
            }

            static void*
            operator new(
                std::size_t size,
                write_now& self,
                auto&)
            {
                std::size_t const off = owner_offset(size);
                std::size_t const total = off + sizeof(write_now*);
                void* p;
                write_now* owner;
                assert(!self.in_use_);
                if(self.in_use_)
                {
                    // Overlap violates the precondition; a private frame
                    // keeps release builds from corrupting the live op.
                    // LCOV_EXCL_START debug builds assert first
                    p = ::operator new(total);
                    owner = nullptr;
                    // LCOV_EXCL_STOP
                }
                else
                {
                    if(self.cached_size_ < total)
                    {
                        void* np = ::operator new(total);
                        ::operator delete(self.cached_frame_);
                        self.cached_frame_ = np;
                        self.cached_size_ = total;
                    }
                    p = self.cached_frame_;
                    owner = &self;
                    self.in_use_ = true;
                }
                std::memcpy(
                    static_cast<char*>(p) + off,
                    &owner, sizeof(owner));
                return p;
            }

            static void
            operator delete(void* p, std::size_t size) noexcept
            {
                write_now* owner;
                std::memcpy(
                    &owner,
                    static_cast<char*>(p) + owner_offset(size),
                    sizeof(owner));
                if(owner)
                    owner->in_use_ = false;
                else
                    ::operator delete(p); // LCOV_EXCL_LINE overlap, release only
            }
        };

        std::coroutine_handle<promise_type> h_;

        ~op_type()
        {
            if(h_)
            {
                // Only the unwind of an abandoned chain destroys a frame
                // that is still awaited.
                auto& p = h_.promise();
                if(!p.done_ && p.owner_ &&
                    !p.env_->is_unwinding())
                    std::terminate(); // LCOV_EXCL_LINE reached only in a death test's child process
                h_.destroy();
            }
        }

        op_type(op_type const&) = delete;
        op_type& operator=(op_type const&) = delete;

        op_type(op_type&& other) noexcept
            : h_(std::exchange(other.h_, nullptr))
        {
        }

        op_type& operator=(op_type&&) = delete;

        bool await_ready() const noexcept
        {
            return h_.promise().done_;
        }

        std::coroutine_handle<> await_suspend(
            std::coroutine_handle<> cont,
            await_context const* env) noexcept
        {
            auto& p = h_.promise();
            p.cont_ = cont;
            p.env_ = env;
            p.owner_ = this;
            return h_;
        }

        [[nodiscard]] results<std::size_t> await_resume()
        {
            auto& p = h_.promise();
            p.owner_ = nullptr;
            if(p.ep_)
                std::rethrow_exception(p.ep_);
            return p.result_;
        }

    private:
        explicit op_type(
            std::coroutine_handle<promise_type> h) noexcept
            : h_(h)
        {
        }
    };

public:
    /// Destroy the object, freeing the cached coroutine frame.
    ~write_now()
    {
        if(cached_frame_)
            ::operator delete(cached_frame_);
    }

    /** Construct from a stream reference.

        @param s The stream to write to. Must outlive this object.
    */
    explicit
    write_now(Stream& s) noexcept
        : stream_(s)
    {
    }

    /// Copy construction is disabled. The frame cache is per-instance.
    write_now(write_now const&) = delete;

    /// Copy assignment is disabled. The frame cache is per-instance.
    write_now& operator=(write_now const&) = delete;

    /** Eagerly write the entire buffer sequence.

        Writes data to the stream by calling `write_some` repeatedly
        until the entire buffer sequence is written or an error
        occurs. The operation attempts to complete synchronously:
        if every `write_some` completes without suspending, the
        entire operation finishes in `await_ready`.

        When the fast path cannot complete, the coroutine suspends
        and continues asynchronously. The internal coroutine frame
        is cached and reused across calls.

        On success, `n` equals `buffer_size(buffers)`. On error, `n`
        counts the bytes written before the error (`n < buffer_size(buffers)`).
        An error that accompanies the write which transfers the final bytes
        is not reported: a completed transfer is a success, so
        `n == buffer_size(buffers)` implies `!ec`. If `buffer_size(buffers) == 0`,
        `write_some` is not called and the operation completes immediately
        with `{std::error_code{}, 0}`. Compare error codes to conditions:
        @li `cond::canceled`: the operation was canceled.
        @li `std::errc::broken_pipe`: the peer closed the connection.

        @pre This object outlives the returned awaitable, including
        its destruction. The awaitable uses this object's cached frame.

        @throws std::bad_alloc If allocating the coroutine frame fails.
        @throws Any exception thrown by the stream's `write_some`.

        @note With `BOOST_CAPY_WRITE_NOW_WORKAROUND` (the default on GCC)
        the caller always suspends. See the class documentation.

        @par Example

        @code
        write_now wn( stream );
        auto [ec, n] = co_await wn( make_buffer( body ) );
        if( ec )
            throw std::system_error( ec );
        @endcode

        @param buffers The buffer sequence to write. Passed by
            value to ensure the sequence lives in the coroutine
            frame across suspension points. The memory it refers to
            is not copied and must remain valid until the operation
            completes.

        @return An awaitable yielding `results<std::size_t>`
            (`(std::error_code, std::size_t)`).

        @see @ref write, @ref WriteStream
    */
// GCC falsely warns that the coroutine promise's
// placement operator new(size_t, write_now&, auto&)
// mismatches operator delete(void*, size_t). Per the
// standard, coroutine deallocation lookup is separate.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif

#if BOOST_CAPY_WRITE_NOW_WORKAROUND
    template<ConstBufferSequence Buffers>
    op_type
    operator()(Buffers buffers)
    {
        std::size_t const total_size = buffer_size(buffers);
        std::size_t total_written = 0;
        detail::consuming_buffers cb(buffers);
        while(total_written < total_size)
        {
            auto [ec, n] =
                co_await stream_.write_some(cb.data());
            cb.consume(n);
            total_written += n;
            if(ec && total_written < total_size)
                co_return results<std::size_t>{
                    ec, total_written};
        }
        co_return results<std::size_t>{
            std::error_code(), total_written};
    }
#else
    template<ConstBufferSequence Buffers>
    op_type
    operator()(Buffers buffers)
    {
        std::size_t const total_size = buffer_size(buffers);
        std::size_t total_written = 0;

        // GCC ICE in expand_expr_real_1 (expr.cc:11376)
        // when the buffer slice spans a co_yield, so
        // the GCC path uses a separate simple coroutine.
        detail::consuming_buffers cb(buffers);
        using inner_t = decltype(stream_.write_some(cb.data()));
        std::optional<inner_t> pending;
        while(total_written < total_size)
        {
            pending.emplace(stream_.write_some(cb.data()));
            if(!pending->await_ready())
                break;
            auto [ec, n] = pending->await_resume();
            pending.reset();
            cb.consume(n);
            total_written += n;
            if(ec && total_written < total_size)
                co_return results<std::size_t>{
                    ec, total_written};
        }

        if(total_written >= total_size)
            co_return results<std::size_t>{
                std::error_code(), total_written};

        co_yield 0;

        {
            // await_ready() already returned false above; resume directly
            // into await_suspend without polling await_ready() again.
            struct resume_pending
            {
                inner_t& inner_;

                bool await_ready() const noexcept
                {
                    return false;
                }

                auto await_suspend(
                    std::coroutine_handle<> h,
                    await_context const* env)
                {
                    return inner_.await_suspend(h, env);
                }

                decltype(auto) await_resume()
                {
                    return inner_.await_resume();
                }
            };

            auto [ec, n] = co_await resume_pending{*pending};
            pending.reset();
            cb.consume(n);
            total_written += n;
            if(ec && total_written < total_size)
                co_return results<std::size_t>{
                    ec, total_written};
        }

        while(total_written < total_size)
        {
            auto [ec, n] =
                co_await stream_.write_some(cb.data());
            cb.consume(n);
            total_written += n;
            if(ec && total_written < total_size)
                co_return results<std::size_t>{
                    ec, total_written};
        }
        co_return results<std::size_t>{
            std::error_code(), total_written};
    }
#endif

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
};

template<WriteStream S>
write_now(S&) -> write_now<S>;

} // namespace capy
} // namespace boost

#endif
