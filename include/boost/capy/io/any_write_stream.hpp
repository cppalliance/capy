//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_IO_ANY_WRITE_STREAM_HPP
#define BOOST_CAPY_IO_ANY_WRITE_STREAM_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/detail/aligned_memory.hpp>
#include <boost/capy/detail/await_suspend_helper.hpp>
#include <boost/capy/buffers.hpp>
#include <boost/capy/detail/buffer_array.hpp>
#include <boost/capy/concept/context_awaitable.hpp>
#include <boost/capy/concept/write_stream.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/results.hpp>

#include <concepts>
#include <coroutine>
#include <cstddef>
#include <exception>
#include <new>
#include <span>
#include <stop_token>
#include <system_error>
#include <utility>

namespace boost {
namespace capy {

class any_stream;

/** Dispatches `write_some` through a type-erased vtable, using preallocated awaitable storage.

    This class provides type erasure for any type satisfying the
    @ref WriteStream concept, enabling runtime polymorphism for
    write operations. It uses cached awaitable storage to achieve
    zero steady-state allocation after construction.

    The wrapper supports two construction modes:
    - **Owning**: Pass by value to transfer ownership. The wrapper
      allocates storage and owns the stream.
    - **Reference**: Pass a pointer to wrap without ownership. The
      pointed-to stream must outlive this wrapper.

    @par Awaitable Preallocation
    The constructor allocates the storage for the type-erased awaitable
    once, so operations do not allocate it piecemeal as traffic
    arrives.

    @par Immediate Completion
    Operations complete immediately without suspending when the
    buffer sequence is empty, or when the underlying stream's
    awaitable reports readiness via `await_ready`.

    @par Thread Safety
    Not thread-safe. Concurrent operations on the same wrapper
    are undefined behavior.

    @par Example
    @par !example example


    @see @ref any_read_stream, @ref any_stream, @ref WriteStream
*/
class any_write_stream
{
    friend class any_stream;

    struct vtable;

    template<WriteStream S, int Mode = 0>
    struct vtable_for_impl;

    // ordered for cache line coherence
    void* stream_ = nullptr;
    vtable const* vt_ = nullptr;
    void* cached_awaitable_ = nullptr;
    // The flag of the awaitable whose operation is active, cleared
    // when the stream ends that operation itself. When the stream
    // was moved from while an operation was in flight, points at
    // disowned_active() so end_operation() still destroys the inner
    // awaitable.
    bool* active_owner_ = nullptr;

    static bool&
    disowned_active() noexcept
    {
        static bool dummy = false;
        return dummy;
    }

    void
    disown() noexcept
    {
        if(active_owner_)
        {
            *active_owner_ = false;
            active_owner_ = &disowned_active();
        }
    }

public:
    /** Destroy the wrapper.

        Ends any operation in flight, then destroys the owned stream
        (if any) and releases the cached awaitable storage.
    */
    ~any_write_stream();

    /** Construct a default instance.

        Constructs an empty wrapper. @ref has_value and `operator bool`
        report the empty state; calling @ref write_some before the
        wrapper holds a stream is undefined behavior.
    */
    any_write_stream() = default;

    /** Copy construction is disabled.

        The awaitable cache is per-instance and cannot be shared.

        @param other The wrapper that would be copied.
    */
    any_write_stream(any_write_stream const& other) = delete;

    /** Copy assignment is disabled.

        The awaitable cache is per-instance and cannot be shared.

        @param other The wrapper that would be assigned from.

        @return A reference to `*this`.
    */
    any_write_stream& operator=(any_write_stream const& other) = delete;

    /** Construct by moving.

        Transfers ownership of the wrapped stream (if owned) and
        cached awaitable storage from `other`. After the move, `other` is
        in a default-constructed state.

        @param other The wrapper to move from.
    */
    any_write_stream(any_write_stream&& other) noexcept
        : stream_(std::exchange(other.stream_, nullptr))
        , vt_(std::exchange(other.vt_, nullptr))
        , cached_awaitable_(std::exchange(other.cached_awaitable_, nullptr))
    {
        other.disown();
        active_owner_ = std::exchange(other.active_owner_, nullptr);
    }

    /** Assign by moving.

        Destroys any owned stream and releases existing resources,
        then transfers ownership from `other`.

        @param other The wrapper to move from.
        @return Reference to this wrapper.
    */
    any_write_stream&
    operator=(any_write_stream&& other) noexcept;

    /** Construct by taking ownership of a WriteStream.

        Allocates storage and moves the stream into this wrapper.
        The wrapper owns the stream and destroys it.

        @par Exception Safety
        Strong guarantee. If an allocation throws, nothing is leaked.

        @throws std::bad_alloc If allocation fails.
        @throws Any exception thrown by moving `s`.

        @param s The stream to take ownership of.
    */
    template<WriteStream S>
        requires (!std::same_as<std::decay_t<S>, any_write_stream>)
    any_write_stream(S s);

    /** Construct by wrapping a WriteStream without ownership.

        Wraps the given stream by pointer. The stream must remain
        valid for the lifetime of this wrapper.

        @throws std::bad_alloc If allocating the awaitable storage fails.

        @param s Pointer to the stream to wrap.
    */
    template<WriteStream S>
    any_write_stream(S* s);

    /** Check if the wrapper contains a valid stream.

        @return `true` if wrapping a stream, `false` if default-constructed
            or moved-from.
    */
    bool
    has_value() const noexcept
    {
        return stream_ != nullptr;
    }

    /** Check if the wrapper contains a valid stream.

        @return `true` if wrapping a stream, `false` if default-constructed
            or moved-from.
    */
    explicit
    operator bool() const noexcept
    {
        return has_value();
    }

    /** Asynchronously write some data from the buffer sequence.

        Writes data from the provided buffer sequence. The operation
        completes when at least one byte is written, the buffer
        sequence is empty, or an error occurs.

        @pre The wrapper must contain a valid stream (`has_value() == true`).

        @par Immediate Completion
        The operation completes immediately without suspending
        the calling coroutine when:
        @li The buffer sequence is empty, returning `{error_code{}, 0}`.
        @li The underlying stream's awaitable reports immediate
            readiness via `await_ready`.

        @par After an Error
        A subsequent call is permitted. The wrapper forwards directly
        to the underlying stream, imposing no stricter rule than
        @ref WriteStream.

        @note This is a partial operation and may not process the
        entire buffer sequence. Use the composed @ref write algorithm
        for guaranteed complete transfer.

        @param buffers The buffer sequence containing data to write.
            Passed by value to ensure the sequence lives in the
            coroutine frame across suspension points; the underlying
            memory regions referenced by `buffers` must remain valid
            until the operation completes.

        @return An awaitable yielding `results<std::size_t>`
            (`(std::error_code, std::size_t)`).
    */
    template<ConstBufferSequence CB>
    auto
    write_some(CB buffers);

protected:
    /** End the operation in flight, if any.

        Destroys the wrapped stream's active operation, which may refer
        to the stream, so an owner must call this before destroying the
        stream. The awaitable that started the operation no longer ends
        it.
    */
    void
    end_operation() noexcept;

    /** Rebind to a new stream after move.

        Updates the internal pointer to reference a new stream object,
        for use when the stream object has moved to a new location.

        @param new_stream The new stream to bind to. Must be the same
            type as the original stream.

        @note Terminates if called on an owning wrapper or with a
            stream of different type than the original.
    */
    template<WriteStream S>
    void
    rebind(S& new_stream) noexcept
    {
        if(vt_ != &vtable_for_impl<S, 0>::value &&
            vt_ != &vtable_for_impl<S, 2>::value)
            std::terminate();
        stream_ = &new_stream;
    }

    any_write_stream(
        void* stream,
        vtable const* vt,
        void* cached_awaitable) noexcept
        : stream_(stream)
        , vt_(vt)
        , cached_awaitable_(cached_awaitable)
    {
    }
};

struct any_write_stream::vtable
{
    // ordered by call frequency for cache line coherence
    void (*construct_awaitable)(
        void* stream,
        void* storage,
        std::span<const_buffer const> buffers);
    bool (*await_ready)(void*);
    std::coroutine_handle<> (*await_suspend)(void*, std::coroutine_handle<>, await_context const*);
    results<std::size_t> (*await_resume)(void*);
    void (*destroy_awaitable)(void*) noexcept;
    std::size_t awaitable_size;
    std::size_t awaitable_align;
    void (*release)(void* stream, void* cached_awaitable) noexcept;
};

template<WriteStream S, int Mode>
struct any_write_stream::vtable_for_impl
{
    using Awaitable = decltype(std::declval<S&>().write_some(
        std::span<const_buffer const>{}));

    static constexpr std::size_t block_align =
        (Mode == 1)
            ? detail::max_align(alignof(Awaitable), alignof(S))
            : alignof(Awaitable);

    static constexpr std::size_t stream_offset =
        detail::align_up(sizeof(Awaitable), alignof(S));

    static constexpr std::size_t block_size =
        (Mode == 1)
            ? stream_offset + sizeof(S)
            : sizeof(Awaitable);

    static void
    do_release_impl(void* stream, void* cached_awaitable) noexcept
    {
        if constexpr (Mode == 1)
            static_cast<S*>(stream)->~S();
        if constexpr (Mode != 2)
            detail::aligned_deallocate(cached_awaitable, block_align);
        else
            (void)cached_awaitable;
    }

    static void
    construct_awaitable_impl(
        void* stream,
        void* storage,
        std::span<const_buffer const> buffers)
    {
        auto& s = *static_cast<S*>(stream);
        ::new(storage) Awaitable(s.write_some(buffers));
    }

    static constexpr vtable value = {
        &construct_awaitable_impl,
        +[](void* p) {
            return static_cast<Awaitable*>(p)->await_ready();
        },
        +[](void* p, std::coroutine_handle<> h, await_context const* env) {
            return detail::call_await_suspend(
                static_cast<Awaitable*>(p), h, env);
        },
        +[](void* p) -> results<std::size_t> {
            auto&& [ec, n] = static_cast<Awaitable*>(p)->await_resume();
            return {ec, n};
        },
        +[](void* p) noexcept {
            static_cast<Awaitable*>(p)->~Awaitable();
        },
        sizeof(Awaitable),
        alignof(Awaitable),
        &do_release_impl
    };
};

inline void
any_write_stream::end_operation() noexcept
{
    if(auto* owner = std::exchange(active_owner_, nullptr))
    {
        *owner = false;
        vt_->destroy_awaitable(cached_awaitable_);
    }
}

inline
any_write_stream::~any_write_stream()
{
    end_operation();
    if(cached_awaitable_)
        vt_->release(stream_, cached_awaitable_);
}

inline any_write_stream&
any_write_stream::operator=(any_write_stream&& other) noexcept
{
    if(this != &other)
    {
        end_operation();
        if(cached_awaitable_)
            vt_->release(stream_, cached_awaitable_);
        other.disown();
        stream_ = std::exchange(other.stream_, nullptr);
        vt_ = std::exchange(other.vt_, nullptr);
        cached_awaitable_ = std::exchange(other.cached_awaitable_, nullptr);
        active_owner_ = std::exchange(other.active_owner_, nullptr);
    }
    return *this;
}

template<WriteStream S>
    requires (!std::same_as<std::decay_t<S>, any_write_stream>)
any_write_stream::any_write_stream(S s)
    : vt_(&vtable_for_impl<S, 1>::value)
{
    using impl = vtable_for_impl<S, 1>;
    void* block = detail::aligned_allocate(
        impl::block_size, impl::block_align);
    struct guard {
        void* p;
        ~guard() {
            if(p)
                detail::aligned_deallocate(p, impl::block_align);
        }
    } g{block};

    void* stream_mem = static_cast<char*>(block) + impl::stream_offset;
    stream_ = ::new(stream_mem) S(std::move(s));
    cached_awaitable_ = block;
    g.p = nullptr;
}

template<WriteStream S>
any_write_stream::any_write_stream(S* s)
    : stream_(s)
    , vt_(&vtable_for_impl<S, 0>::value)
{
    using impl = vtable_for_impl<S, 0>;
    cached_awaitable_ = detail::aligned_allocate(
        impl::block_size, impl::block_align);
}

template<ConstBufferSequence CB>
auto
any_write_stream::write_some(CB buffers)
{
    constexpr bool is_single =
        std::convertible_to<CB, const_buffer>;
    using storage_type = std::conditional_t<
        is_single,
        const_buffer,
        detail::const_buffer_array<detail::max_iovec_>>;

    struct awaitable
    {
        any_write_stream* self_;
        storage_type bufs_;
        // Set while this awaitable, not another on the same stream,
        // holds the stream's inner awaitable.
        bool owns_ = false;

        // A chain unwound while suspended here never reaches
        // await_resume, so the inner awaitable is destroyed here.
        ~awaitable()
        {
            if(owns_)
            {
                owns_ = false;
                self_->active_owner_ = nullptr;
                self_->vt_->destroy_awaitable(self_->cached_awaitable_);
            }
        }

        awaitable(
            any_write_stream* self,
            CB const& buffers) noexcept
            : self_(self)
            , bufs_(buffers)
        {
        }

        awaitable(awaitable&& other) noexcept
            : self_(std::exchange(other.self_, nullptr))
            , bufs_(other.bufs_)
            , owns_(std::exchange(other.owns_, false))
        {
            if(owns_)
                self_->active_owner_ = &owns_;
        }

        std::span<const_buffer const>
        as_span() const noexcept
        {
            if constexpr (is_single)
                return {&bufs_, bufs_.size() ? 1u : 0u};
            else
                return bufs_.to_span();
        }

        bool
        await_ready()
        {
            auto const sp = as_span();
            // An empty write never touches the underlying stream
            if(sp.empty())
                return true;

            if(self_->active_owner_)
                self_->end_operation();
            self_->vt_->construct_awaitable(
                self_->stream_,
                self_->cached_awaitable_,
                sp);
            owns_ = true;
            self_->active_owner_ = &owns_;

            return self_->vt_->await_ready(
                self_->cached_awaitable_);
        }

        std::coroutine_handle<>
        await_suspend(std::coroutine_handle<> h, await_context const* env)
        {
            return self_->vt_->await_suspend(
                self_->cached_awaitable_, h, env);
        }

        [[nodiscard]] results<std::size_t>
        await_resume()
        {
            if(!owns_)
                return {std::error_code(), 0};
            struct guard {
                awaitable* a;
                ~guard() {
                    a->owns_ = false;
                    a->self_->active_owner_ = nullptr;
                    a->self_->vt_->destroy_awaitable(
                        a->self_->cached_awaitable_);
                }
            } g{this};
            return self_->vt_->await_resume(
                self_->cached_awaitable_);
        }
    };
    return awaitable{this, buffers};
}

} // namespace capy
} // namespace boost

#endif
