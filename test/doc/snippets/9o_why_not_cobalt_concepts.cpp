//
// Copyright (c) 2026 Steve Gerbino
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Compiled fragments shown in pages/9.design/9o.WhyNotCobaltConcepts.adoc.

#include "../doc_warnings.hpp"

#include <boost/capy/buffers.hpp>
#include <boost/capy/concept/context_awaitable.hpp>
#include <boost/capy/concept/context_runnable.hpp>
#include <boost/capy/concept/write_stream.hpp>
#include <boost/capy/io/any_write_stream.hpp>
#include <boost/capy/task.hpp>

#include <concepts>
#include <coroutine>
#include <cstddef>
#include <exception>
#include <new>
#include <system_error>
#include <type_traits>
#include <utility>

namespace capy = boost::capy;

namespace {

// tag::capy_signature[]
// Capy
capy::task<> my_algo(capy::any_write_stream& stream);
// end::capy_signature[]

static_assert(capy::ContextAwaitable<capy::task<>>);
static_assert(capy::ContextRunnable<capy::task<>>);
static_assert(capy::ContextRunnable<capy::task<int>>);

namespace context_propagation {

// Shows the protocol signature; the declaration is the fragment.
struct child_operation
{
    // tag::await_suspend_env[]
    auto await_suspend(std::coroutine_handle<> h, capy::await_context const* env);
    // end::await_suspend_env[]
};

} // namespace context_propagation

// tag::semantics_quote[]
// From capy/concept/write_stream.hpp

// @par Semantic Requirements
//
// Attempts to write up to `buffer_size( buffers )` bytes from
// the buffer sequence to the stream.
//
// If `buffer_size( buffers ) > 0`:
//
// @li If `!ec`, then `n >= 1 && n <= buffer_size( buffers )`.
//     `n` bytes were written from the buffer sequence.
// @li If `ec`, then `n >= 0 && n < buffer_size( buffers )`.
//     `n` is the number of bytes written before the I/O
//     contingency arose.
//
// Equivalently, `n == buffer_size( buffers )` implies `!ec`. A
// completion that writes the entire buffer sequence is a success, even
// when the underlying operation also signals a contingency. That
// contingency is reported on a subsequent write. This lets generic
// composition algorithms such as `when_all` and `when_any` distinguish
// a completed transfer from a failure.
//
// If `buffers_empty( buffers )` is `true`, `n` is 0. The empty
// buffer is not itself a cause for error, but `ec` may reflect
// the state of the stream.
//
// Buffers in the sequence are consumed in order.
//
// ...
//
// @par Buffer Lifetime
//
// The caller must ensure that the memory referenced by `buffers`
// remains valid until the `co_await` expression returns.
// end::semantics_quote[]

// tag::lifetime_warning[]
// @warning **Pass buffer sequences by value.** A by-value parameter
// is copied into the coroutine frame, or into the awaitable's state.
// The returned awaitable is therefore self-contained. A caller may
// store it, move it across threads, or wrap it into a sender without
// lifetime concerns. A by-const-reference parameter binds to caller
// storage. It is safe only when `co_await` consumes the awaitable
// immediately, in the same scope. Storing such an awaitable produces
// a dangling reference.
// end::lifetime_warning[]

namespace awaitable_storage {

using boost::capy::ConstBufferSequence;
using boost::capy::WriteStream;

// Scaffolding mirror of the real class shape so that the tagged
// regions, quoted from capy/io/any_write_stream.hpp, parse exactly
// as the page shows them.
class any_write_stream
{
    struct vtable
    {
        std::size_t awaitable_size;
    };

    template<WriteStream S, int Mode = 0>
    struct vtable_for_impl
    {
        static constexpr std::size_t block_size = sizeof(S);
        static constexpr std::size_t block_align = alignof(S);
        static constexpr std::size_t stream_offset = 0;
        static constexpr vtable value{sizeof(S)};
    };

    vtable const* vt_ = nullptr;
    void* stream_ = nullptr;
    void* cached_awaitable_ = nullptr;

public:
    template<WriteStream S>
        requires (!std::same_as<std::decay_t<S>, any_write_stream>)
    any_write_stream(S s);

    template<ConstBufferSequence CB>
    auto write_some(CB buffers);
};

// tag::any_write_some_template[]
template<ConstBufferSequence CB>
auto
any_write_stream::write_some(CB buffers)
{
    // ...
}
// end::any_write_some_template[]

// tag::ctor_prealloc[]
// capy/io/any_write_stream.hpp
template<WriteStream S>
    requires (!std::same_as<std::decay_t<S>, any_write_stream>)
any_write_stream::any_write_stream(S s)
    : vt_(&vtable_for_impl<S, 1>::value)
{
    using impl = vtable_for_impl<S, 1>;
    void* block = boost::capy::detail::aligned_allocate(
        impl::block_size, impl::block_align);
    // ...
    void* stream_mem = static_cast<char*>(block) + impl::stream_offset;
    stream_ = ::new(stream_mem) S(std::move(s));
    cached_awaitable_ = block;
    // ...
}
// end::ctor_prealloc[]

} // namespace awaitable_storage

static_assert(capy::WriteStream<capy::any_write_stream>);

} // namespace
