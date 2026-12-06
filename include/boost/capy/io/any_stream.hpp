//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_IO_ANY_STREAM_HPP
#define BOOST_CAPY_IO_ANY_STREAM_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/concept/read_stream.hpp>
#include <boost/capy/concept/write_stream.hpp>
#include <boost/capy/io/any_read_stream.hpp>
#include <boost/capy/io/any_write_stream.hpp>

#include <concepts>

namespace boost {
namespace capy {

/** Dispatches `read_some` and `write_some` through independent type-erased vtables.

    This class provides type erasure for any type satisfying both
    the @ref ReadStream and @ref WriteStream concepts, enabling
    runtime polymorphism for bidirectional I/O operations.

    Inherits from both @ref any_read_stream and @ref any_write_stream,
    providing `read_some` and `write_some` operations. Each base
    maintains its own cached awaitable storage, allowing concurrent
    read and write operations.

    The wrapper supports two construction modes:
    - **Owning**: Pass by value to transfer ownership. The wrapper
      allocates storage and owns the stream.
    - **Reference**: Pass a pointer to wrap without ownership. The
      pointed-to stream must outlive this wrapper.

    @par Implicit Conversion
    This class implicitly converts to `any_read_stream&` or
    `any_write_stream&`, allowing it to be passed to functions
    that accept only one capability. Moving from one base reference
    empties that base only; the wrapper is then unusable.

    @par Thread Safety
    Not thread-safe for concurrent operations of the same kind
    (two concurrent reads or two concurrent writes are undefined
    behavior). One read and one write may be in flight simultaneously,
    provided the underlying stream supports concurrent read and write.

    @par Example
    @par !example example


    @see @ref any_read_stream, @ref any_write_stream, @ref ReadStream, @ref WriteStream
*/
class any_stream
    : public any_read_stream
    , public any_write_stream
{
    template<class S, bool Owning>
    struct combined_layout
    {
        using ReadAwaitable =
            typename any_read_stream::vtable_for_impl<S, 0>::Awaitable;
        using WriteAwaitable =
            typename any_write_stream::vtable_for_impl<S, 0>::Awaitable;

        static constexpr std::size_t rw_align =
            detail::max_align(
                alignof(ReadAwaitable),
                alignof(WriteAwaitable));

        static constexpr std::size_t block_align =
            Owning
                ? detail::max_align(rw_align, alignof(S))
                : rw_align;

        static constexpr std::size_t write_offset =
            detail::align_up(
                sizeof(ReadAwaitable),
                alignof(WriteAwaitable));

        static constexpr std::size_t stream_offset =
            detail::align_up(
                write_offset + sizeof(WriteAwaitable),
                alignof(S));

        static constexpr std::size_t block_size =
            Owning
                ? stream_offset + sizeof(S)
                : write_offset + sizeof(WriteAwaitable);

        static void
        do_release_impl(void* stream, void* cached_awaitable) noexcept
        {
            if constexpr (Owning)
                static_cast<S*>(stream)->~S();
            detail::aligned_deallocate(cached_awaitable, block_align);
        }

        static constexpr any_read_stream::vtable read_vtable = {
            &any_read_stream::vtable_for_impl<S, 0>::construct_awaitable_impl,
            any_read_stream::vtable_for_impl<S, 0>::value.await_ready,
            any_read_stream::vtable_for_impl<S, 0>::value.await_suspend,
            any_read_stream::vtable_for_impl<S, 0>::value.await_resume,
            any_read_stream::vtable_for_impl<S, 0>::value.destroy_awaitable,
            sizeof(ReadAwaitable),
            alignof(ReadAwaitable),
            &do_release_impl
        };
    };

public:
    /** Destroy the wrapper.

        Ends any operation in flight, then destroys the owned stream
        (if any) and releases the cached awaitable storage.
    */
    ~any_stream()
    {
        any_read_stream::end_operation();
        any_write_stream::end_operation();
    }

    /** Construct a default instance.

        Constructs an empty wrapper. @ref has_value and `operator bool`
        report the empty state; calling `read_some` or `write_some`
        before the wrapper holds a stream is undefined behavior.
    */
    any_stream() = default;

    /** Copy construction is disabled.

        The awaitable caches are per-instance and cannot be shared.

        @param other The wrapper that would be copied.
    */
    any_stream(any_stream const& other) = delete;

    /** Copy assignment is disabled.

        The awaitable caches are per-instance and cannot be shared.

        @param other The wrapper that would be assigned from.

        @return A reference to `*this`.
    */
    any_stream& operator=(any_stream const& other) = delete;

    /** Construct by moving.

        Transfers ownership from both bases and the owned stream (if any).

        @param other The wrapper to move from.
    */
    any_stream(any_stream&& other) noexcept
        : any_read_stream(std::move(static_cast<any_read_stream&>(other)))
        , any_write_stream(std::move(static_cast<any_write_stream&>(other)))
    {
    }

    /** Assign by moving.

        Destroys any owned stream and releases existing resources,
        then transfers ownership from `other`.

        @param other The wrapper to move from.
        @return Reference to this wrapper.
    */
    any_stream&
    operator=(any_stream&& other) noexcept
    {
        if(this != &other)
        {
            any_read_stream::end_operation();
            any_write_stream::end_operation();
            static_cast<any_write_stream&>(*this) =
                std::move(static_cast<any_write_stream&>(other));
            static_cast<any_read_stream&>(*this) =
                std::move(static_cast<any_read_stream&>(other));
        }
        return *this;
    }

    /** Construct by taking ownership of a bidirectional stream.

        Allocates storage and moves the stream into this wrapper.
        The wrapper owns the stream and destroys it.

        @par Exception Safety
        Strong guarantee. If allocation or move construction throws,
        nothing is leaked.

        @throws std::bad_alloc If allocation fails.
        @throws Any exception thrown by moving `s`.

        @param s The stream to take ownership of. Must satisfy both
            @ref ReadStream and @ref WriteStream.
    */
    template<class S>
        requires ReadStream<S> && WriteStream<S> &&
            (!std::same_as<std::decay_t<S>, any_stream>)
    any_stream(S s)
    {
        using layout = combined_layout<S, true>;
        void* block = detail::aligned_allocate(
            layout::block_size, layout::block_align);
        struct guard {
            void* p;
            ~guard() {
                if(p)
                    detail::aligned_deallocate(p, layout::block_align);
            }
        } g{block};

        auto* base = static_cast<char*>(block);
        S* ptr = ::new(base + layout::stream_offset) S(std::move(s));
        g.p = nullptr;

        static_cast<any_read_stream&>(*this) = any_read_stream(
            ptr, &layout::read_vtable, base);
        static_cast<any_write_stream&>(*this) = any_write_stream(
            ptr,
            &any_write_stream::vtable_for_impl<S, 2>::value,
            base + layout::write_offset);
    }

    /** Construct by wrapping a bidirectional stream without ownership.

        Wraps the given stream by pointer. The stream must remain
        valid for the lifetime of this wrapper.

        @throws std::bad_alloc If allocating the awaitable storage fails.

        @param s Pointer to the stream to wrap. Must satisfy both
            @ref ReadStream and @ref WriteStream.
    */
    template<class S>
        requires ReadStream<S> && WriteStream<S>
    any_stream(S* s)
    {
        using layout = combined_layout<S, false>;
        auto* base = static_cast<char*>(detail::aligned_allocate(
            layout::block_size, layout::block_align));
        static_cast<any_read_stream&>(*this) = any_read_stream(
            s, &layout::read_vtable, base);
        static_cast<any_write_stream&>(*this) = any_write_stream(
            s,
            &any_write_stream::vtable_for_impl<S, 2>::value,
            base + layout::write_offset);
    }

    /** Check if the wrapper contains a valid stream.

        Both bases must be valid for the wrapper to be valid.

        @return `true` if wrapping a stream, `false` if default-constructed
            or moved-from.
    */
    bool
    has_value() const noexcept
    {
        return any_read_stream::has_value() &&
               any_write_stream::has_value();
    }

    /** Check if the wrapper contains a valid stream.

        Both bases must be valid for the wrapper to be valid.

        @return `true` if wrapping a stream, `false` if default-constructed
            or moved-from.
    */
    explicit
    operator bool() const noexcept
    {
        return has_value();
    }
};

} // namespace capy
} // namespace boost

#endif
