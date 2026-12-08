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

/** Satisfies `ConstBufferSequence` without being default-constructible.

    This type satisfies @ref ConstBuffer and @ref ConstBufferSequence,
    and deletes its default constructor. Pair it with
    @ref const_buffer_sequence_archetype as unevaluated parameter types
    in `requires`-clauses to verify that a function template accepts
    both single buffers and multi-buffer sequences.

    @par Example
    @par !example example

    @see @ref const_buffer_sequence_archetype, @ref ConstBuffer, @ref ConstBufferSequence, @ref WriteStream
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

/** Satisfies `MutableBufferSequence` without being default-constructible.

    This type satisfies @ref MutableBuffer and @ref MutableBufferSequence,
    and deletes its default constructor. Pair it with
    @ref mutable_buffer_sequence_archetype as unevaluated parameter types
    in `requires`-clauses to verify that a function template accepts
    both single buffers and multi-buffer sequences.

    @par Example
    @par !example example

    @see @ref mutable_buffer_sequence_archetype, @ref MutableBuffer, @ref MutableBufferSequence, @ref ReadStream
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

/** Satisfies `ConstBufferSequence` as a range without being default-constructible.

    This type satisfies @ref ConstBufferSequence as a bidirectional range
    of @ref const_buffer while remaining distinct from @ref ConstBuffer.
    Use it alongside @ref const_buffer_archetype as an unevaluated
    parameter type in `requires`-clauses to verify that a function
    template accepts multi-buffer sequences as well as single buffers.

    @par Example
    @par !example example

    @see @ref const_buffer_archetype, @ref ConstBufferSequence, @ref WriteStream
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

/** Satisfies `MutableBufferSequence` as a range without being default-constructible.

    This type satisfies @ref MutableBufferSequence as a bidirectional range
    of @ref mutable_buffer while remaining distinct from @ref MutableBuffer
    and @ref ConstBuffer. Use it alongside @ref mutable_buffer_archetype as
    an unevaluated parameter type in `requires`-clauses to verify that a
    function template accepts multi-buffer sequences as well as single
    buffers.

    @par Example
    @par !example example

    @see @ref mutable_buffer_archetype, @ref MutableBufferSequence, @ref ReadStream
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
