//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_CONCEPT_BUFFER_ARCHETYPE_HPP
#define BOOST_CAPY_CONCEPT_BUFFER_ARCHETYPE_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/buffers.hpp>

namespace boost {
namespace capy {

/** Archetype for the single-buffer case of `ConstBufferSequence`.

    Models @ref ConstBuffer and @ref ConstBufferSequence while deleting
    its default constructor so generic code relies only on copy, move,
    and conversion to @ref const_buffer.

    Provided for two compile-time uses:
    @li Instantiating generic algorithms constrained on @ref ConstBuffer
        or @ref ConstBufferSequence (for example, via explicit template
        instantiation or taking a function-template address) to verify
        their bodies rely only on the concept's syntactic requirements.
    @li Expressing higher-level stream, sink, or framing concepts whose
        `requires`-clauses check a buffer-accepting member function
        template (because C++20 `requires`-expressions cannot introduce
        nested template parameters).

    @note A @ref ConstBufferSequence is either a single @ref ConstBuffer
    or a bidirectional range of buffers. Because this type converts to
    @ref const_buffer, a non-template overload taking `const_buffer`
    accepts it too. Pair `const_buffer_archetype` with
    @ref const_buffer_sequence_archetype in concept `requires`-clauses
    so both cases are checked (as @ref WriteStream does).

    @par Example
    @par !example example

    @see @ref const_buffer_sequence_archetype, @ref mutable_buffer_archetype, @ref ConstBuffer, @ref ConstBufferSequence, @ref WriteStream
*/
struct const_buffer_archetype
{
    /// Default construction is not permitted.
    const_buffer_archetype() = delete;

    /** Construct a copy.

        @param other The archetype to copy.
    */
    const_buffer_archetype(const_buffer_archetype const& other) = default;

    /** Construct by moving.

        @param other The archetype to move from.
    */
    const_buffer_archetype(const_buffer_archetype&& other) = default;

    /** Assign by copying.

        @param other The archetype to copy.

        @return A reference to `*this`.
    */
    const_buffer_archetype& operator=(const_buffer_archetype const& other) = default;

    /** Assign by moving.

        @param other The archetype to move from.

        @return A reference to `*this`.
    */
    const_buffer_archetype& operator=(const_buffer_archetype&& other) = default;

    /** Convert to const_buffer.

        @return An empty `const_buffer`.
    */
    operator const_buffer() const noexcept { return {}; }
};

/** Archetype for the single-buffer case of `MutableBufferSequence`.

    Models @ref MutableBuffer and @ref MutableBufferSequence while
    deleting its default constructor so generic code relies only on copy,
    move, and conversion to @ref mutable_buffer and @ref const_buffer.

    Provided for two compile-time uses:
    @li Instantiating generic algorithms constrained on
        @ref MutableBuffer or @ref MutableBufferSequence (for example,
        via explicit template instantiation or taking a function-template
        address) to verify their bodies rely only on the concept's
        syntactic requirements.
    @li Expressing higher-level stream or source concepts whose
        `requires`-clauses check a buffer-accepting member function
        template.

    @note A @ref MutableBufferSequence is either a single
    @ref MutableBuffer or a bidirectional range of mutable buffers.
    Because this type converts to @ref mutable_buffer, a non-template
    overload taking `mutable_buffer` accepts it too. Pair
    `mutable_buffer_archetype` with
    @ref mutable_buffer_sequence_archetype in concept `requires`-clauses
    so both cases are checked (as @ref ReadStream does).

    @par Example
    @par !example example

    @see @ref mutable_buffer_sequence_archetype, @ref const_buffer_archetype, @ref MutableBuffer, @ref MutableBufferSequence, @ref ReadStream
*/
struct mutable_buffer_archetype
{
    /// Default construction is not permitted.
    mutable_buffer_archetype() = delete;

    /** Construct a copy.

        @param other The archetype to copy.
    */
    mutable_buffer_archetype(mutable_buffer_archetype const& other) = default;

    /** Construct by moving.

        @param other The archetype to move from.
    */
    mutable_buffer_archetype(mutable_buffer_archetype&& other) = default;

    /** Assign by copying.

        @param other The archetype to copy.

        @return A reference to `*this`.
    */
    mutable_buffer_archetype& operator=(mutable_buffer_archetype const& other) = default;

    /** Assign by moving.

        @param other The archetype to move from.

        @return A reference to `*this`.
    */
    mutable_buffer_archetype& operator=(mutable_buffer_archetype&& other) = default;

    /** Convert to mutable_buffer.

        @return An empty `mutable_buffer`.
    */
    operator mutable_buffer() const noexcept { return {}; }

    /** Convert to const_buffer.

        @return An empty `const_buffer`.
    */
    operator const_buffer() const noexcept { return {}; }
};

/** Archetype for the multi-buffer range case of `ConstBufferSequence`.

    Models @ref ConstBufferSequence as a bidirectional range of
    @ref const_buffer while remaining distinct from @ref ConstBuffer and
    deleting its default constructor.

    Use it alongside @ref const_buffer_archetype when checking generic
    @ref ConstBufferSequence algorithms in `static_assert` tests or when
    writing `requires`-clauses for stream and sink concepts so both the
    single-buffer case and the multi-buffer range case are verified.

    @par Example
    @par !example example

    @see @ref const_buffer_archetype, @ref mutable_buffer_sequence_archetype, @ref ConstBufferSequence, @ref WriteStream
*/
struct const_buffer_sequence_archetype
{
    /// Default construction is not permitted.
    const_buffer_sequence_archetype() = delete;

    /** Construct a copy.

        @param other The archetype to copy.
    */
    const_buffer_sequence_archetype(const_buffer_sequence_archetype const& other) = default;

    /** Construct by moving.

        @param other The archetype to move from.
    */
    const_buffer_sequence_archetype(const_buffer_sequence_archetype&& other) = default;

    /** Assign by copying.

        @param other The archetype to copy.

        @return A reference to `*this`.
    */
    const_buffer_sequence_archetype& operator=(const_buffer_sequence_archetype const& other) = default;

    /** Assign by moving.

        @param other The archetype to move from.

        @return A reference to `*this`.
    */
    const_buffer_sequence_archetype& operator=(const_buffer_sequence_archetype&& other) = default;

    /// Return an iterator to the beginning of the empty range.
    const_buffer const* begin() const noexcept { return nullptr; }

    /// Return an iterator to the end of the empty range.
    const_buffer const* end() const noexcept { return nullptr; }
};

/** Archetype for the multi-buffer range case of `MutableBufferSequence`.

    Models @ref MutableBufferSequence as a bidirectional range of
    @ref mutable_buffer while remaining distinct from @ref MutableBuffer
    and @ref ConstBuffer and deleting its default constructor.

    Use it alongside @ref mutable_buffer_archetype when checking generic
    @ref MutableBufferSequence algorithms in `static_assert` tests or
    when writing `requires`-clauses for stream and source concepts so
    both the single-buffer case and the multi-buffer range case are
    verified.

    @par Example
    @par !example example

    @see @ref mutable_buffer_archetype, @ref const_buffer_sequence_archetype, @ref MutableBufferSequence, @ref ReadStream
*/
struct mutable_buffer_sequence_archetype
{
    /// Default construction is not permitted.
    mutable_buffer_sequence_archetype() = delete;

    /** Construct a copy.

        @param other The archetype to copy.
    */
    mutable_buffer_sequence_archetype(mutable_buffer_sequence_archetype const& other) = default;

    /** Construct by moving.

        @param other The archetype to move from.
    */
    mutable_buffer_sequence_archetype(mutable_buffer_sequence_archetype&& other) = default;

    /** Assign by copying.

        @param other The archetype to copy.

        @return A reference to `*this`.
    */
    mutable_buffer_sequence_archetype& operator=(mutable_buffer_sequence_archetype const& other) = default;

    /** Assign by moving.

        @param other The archetype to move from.

        @return A reference to `*this`.
    */
    mutable_buffer_sequence_archetype& operator=(mutable_buffer_sequence_archetype&& other) = default;

    /// Return an iterator to the beginning of the empty range.
    mutable_buffer const* begin() const noexcept { return nullptr; }

    /// Return an iterator to the end of the empty range.
    mutable_buffer const* end() const noexcept { return nullptr; }
};

} // namespace capy
} // namespace boost

#endif
