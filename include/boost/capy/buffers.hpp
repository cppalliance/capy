//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
// Copyright (c) 2026 Steve Gerbino
// Copyright (c) 2026 Andrzej Krzemieński
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_BUFFERS_HPP
#define BOOST_CAPY_BUFFERS_HPP

#include <boost/capy/detail/config.hpp>
#if BOOST_CAPY_HAS_CONCEPTS
# include <concepts>
# include <ranges>
#endif
#include <cstddef>
#include <iterator>
#include <memory>
#include <type_traits>

// https://www.boost.org/doc/libs/1_65_0/doc/html/boost_asio/reference/ConstBufferSequence.html

namespace boost {
namespace capy {

class const_buffer;
class mutable_buffer;

/** Refer to a contiguous region of writable memory without owning it.

    Represents a pointer and size pair for a modifiable byte range.
    Does not own, allocate, or copy the memory: copying a buffer copies
    the pointer and size only. The memory must stay valid until every
    operation using the buffer completes. Satisfies
    `MutableBufferSequence` (as a single-element sequence) and is
    implicitly convertible to `const_buffer`.

    @see @ref const_buffer, @ref MutableBufferSequence
*/
class mutable_buffer
{
    void* p_ = nullptr;
    std::size_t n_ = 0;

public:
    /// Construct an empty buffer.
    mutable_buffer() = default;

    /** Construct a copy.

        @param other The buffer to copy.
    */
    mutable_buffer(
        mutable_buffer const& other) = default;

    /** Assign by copying.

        @param other The buffer to copy.

        @return A reference to `*this`.
    */
    mutable_buffer& operator=(
        mutable_buffer const& other) = default;

    /** Construct from a pointer and size.

        Takes `void*` so a pointer to any object type binds without a
        cast, since the buffer represents a raw, untyped writable
        region.

        @param data A pointer to the first byte of the region.

        @param size The size of the region, in bytes.
    */
    constexpr mutable_buffer(
        void* data, std::size_t size) noexcept
        : p_(data)
        , n_(size)
    {
    }

    /** Return a pointer to the memory region.

        Returns `void*`, symmetric with the constructor, so the
        caller can reinterpret the raw region as whatever type it needs.

        @return A pointer to the first byte of the region.
    */
    constexpr void* data() const noexcept
    {
        return p_;
    }

    /** Return the size in bytes.

        @return The size of the region, in bytes.
    */
    constexpr std::size_t size() const noexcept
    {
        return n_;
    }

    /** Advance the buffer start, shrinking the region.

        @param n Bytes to skip. Clamped to `size()`.

        @return A reference to `*this`.
    */
    constexpr mutable_buffer&
    operator+=(std::size_t n) noexcept
    {
        if(n > n_)
            n = n_;
        if(n != 0)
        {
            p_ = static_cast<unsigned char*>(p_) + n;
            n_ -= n;
        }
        return *this;
    }
};

/** Refer to a contiguous region of read-only memory without owning it.

    Represents a pointer and size pair for a non-modifiable byte range.
    Does not own, allocate, or copy the memory: copying a buffer copies
    the pointer and size only. The memory must stay valid until every
    operation using the buffer completes. Satisfies
    `ConstBufferSequence` (as a single-element sequence). Implicitly
    constructible from `mutable_buffer`.

    @see @ref mutable_buffer, @ref ConstBufferSequence
*/
class const_buffer
{
    void const* p_ = nullptr;
    std::size_t n_ = 0;

public:
    /// Construct an empty buffer.
    const_buffer() = default;

    /** Construct a copy.

        @param other The buffer to copy.
    */
    const_buffer(const_buffer const& other) = default;

    /** Assign by copying.

        @param other The buffer to copy.

        @return A reference to `*this`.
    */
    const_buffer& operator=(
        const_buffer const& other) = default;

    /** Construct from a pointer and size.

        Takes `void const*` so a pointer to any object type binds
        without a cast, since the buffer represents a raw, untyped
        read-only region.

        @param data A pointer to the first byte of the region.

        @param size The size of the region, in bytes.
    */
    constexpr const_buffer(
        void const* data, std::size_t size) noexcept
        : p_(data)
        , n_(size)
    {
    }

    /** Construct from mutable_buffer.

        @param b The writable buffer whose region is referenced.
    */
    constexpr const_buffer(
        mutable_buffer const& b) noexcept
        : p_(b.data())
        , n_(b.size())
    {
    }

    /** Return a pointer to the memory region.

        Returns `void const*`, symmetric with the constructor, so the
        caller can reinterpret the raw region as whatever type it needs.

        @return A pointer to the first byte of the region.
    */
    constexpr void const* data() const noexcept
    {
        return p_;
    }

    /** Return the size in bytes.

        @return The size of the region, in bytes.
    */
    constexpr std::size_t size() const noexcept
    {
        return n_;
    }

    /** Advance the buffer start, shrinking the region.

        @param n Bytes to skip. Clamped to `size()`.

        @return A reference to `*this`.
    */
    constexpr const_buffer&
    operator+=(std::size_t n) noexcept
    {
        if(n > n_)
            n = n_;
        if(n != 0)
        {
            p_ = static_cast<unsigned char const*>(p_) + n;
            n_ -= n;
        }
        return *this;
    }
};

#if BOOST_CAPY_HAS_CONCEPTS

/** Type recognized by the library as a _buffer_ (a handle to contiguous memory region) with const access to data.

    @par Semantic Requirements

    After the conversion to @ref const_buffer `b`, `b.data()` and `b.size()`
    designate a valid contiguous memory region. The region shall remain valid
    for the duration of an operation represented by the concept-constrained
    function template call.

    @note Function templates in this library constrained by this concept,
    such as @ref buffer_size, are often `noexcept`, so if this conversion
    throws, this results in calling `std::terminate()`.

    @note `std::convertible_to` implies that @ref const_buffer
    can also be explicitly constructed from `T const&` with the same effect as the
    implicit conversion.

    @see @ref const_buffer, @ref MutableBuffer
*/
template<typename T>
concept ConstBuffer =
    std::convertible_to<T const&, const_buffer>;

/** Type recognized by the library as a _buffer_ (a handle to contiguous memory region) with mutable access to data.

    @par Semantic Requirements

    After the conversion to @ref mutable_buffer or @ref const_buffer `b`, `b.data()` and `b.size()`
    designate a valid contiguous memory region. The region shall remain valid
    for the duration of an operation represented by the concept-constrained
    function template call.

    @note Function templates in this library constrained by this concept,
    such as @ref buffer_size, are often `noexcept`, so if this conversion
    throws, this results in calling `std::terminate()`.

    @note `std::convertible_to` implies that @ref mutable_buffer
    can also be explicitly constructed from `T const&` with the same effect as the
    implicit conversion.

    @note A type that has a non-explicit conversion operator to `mutable_buffer`
    does not automatically satisfy the requirement of being convertible to
    `const_buffer`.

    @see @ref mutable_buffer, @ref ConstBuffer
*/
template<typename T>
concept MutableBuffer =
    ConstBuffer<T> && std::convertible_to<T const&, mutable_buffer>;

#else // BOOST_CAPY_HAS_CONCEPTS

namespace detail {

template<class T>
struct is_const_buffer : std::is_convertible<T const&, const_buffer> {};

template<class T>
struct is_mutable_buffer : std::conjunction<
    is_const_buffer<T>,
    std::is_convertible<T const&, mutable_buffer>> {};

using std::begin;
using std::end;

template<class T>
constexpr auto
adl_begin(T& t) noexcept(noexcept(begin(t))) -> decltype(begin(t))
{
    return begin(t);
}

template<class T>
constexpr auto
adl_end(T& t) noexcept(noexcept(end(t))) -> decltype(end(t))
{
    return end(t);
}

template<class T, class = void>
struct is_bidirectional_buffer_range : std::false_type {};

template<class T>
struct is_bidirectional_buffer_range<T, std::void_t<
    decltype(adl_begin(std::declval<T const&>())),
    decltype(adl_end(std::declval<T const&>())),
    decltype(*std::declval<decltype(adl_begin(std::declval<T const&>()))&>()),
    typename std::iterator_traits<decltype(adl_begin(std::declval<T const&>()))>::iterator_category
>> : std::conjunction<
    std::is_convertible<
        typename std::iterator_traits<decltype(adl_begin(std::declval<T const&>()))>::iterator_category,
        std::bidirectional_iterator_tag>,
    is_const_buffer<
        typename std::iterator_traits<decltype(adl_begin(std::declval<T const&>()))>::value_type>,
    std::is_convertible<
        decltype(*std::declval<decltype(adl_begin(std::declval<T const&>()))&>()),
        const_buffer>> {};

template<class T>
struct is_const_buffer_sequence : std::conjunction<
    std::is_copy_constructible<T>,
    std::disjunction<
        is_const_buffer<T>,
        is_bidirectional_buffer_range<T>>> {};

template<class T, class = void>
struct is_mutable_buffer_range : std::false_type {};

template<class T>
struct is_mutable_buffer_range<T, std::void_t<
    decltype(adl_begin(std::declval<T const&>())),
    decltype(*std::declval<decltype(adl_begin(std::declval<T const&>()))&>())
>> : std::conjunction<
    is_bidirectional_buffer_range<T>,
    is_mutable_buffer<
        typename std::iterator_traits<decltype(adl_begin(std::declval<T const&>()))>::value_type>,
    std::is_convertible<
        decltype(*std::declval<decltype(adl_begin(std::declval<T const&>()))&>()),
        mutable_buffer>> {};

template<class T>
struct is_mutable_buffer_sequence : std::conjunction<
    is_const_buffer_sequence<T>,
    std::disjunction<
        is_mutable_buffer<T>,
        std::conjunction<
            std::negation<is_const_buffer<T>>,
            is_mutable_buffer_range<T>>>> {};

} // namespace detail

#endif // BOOST_CAPY_HAS_CONCEPTS

namespace detail {

struct buffer_sequence_begin_fn
{
#if BOOST_CAPY_HAS_CONCEPTS
    /** Return a pointer to a single buffer, forming a one-element range.

        The returned pointer remains valid only while `b` stays alive.

        @param b A single buffer.

        @return A pointer to `b`.
    */
    template<ConstBuffer ConvertibleToBuffer>
#else
    template<class ConvertibleToBuffer,
        std::enable_if_t<detail::is_const_buffer<ConvertibleToBuffer>::value, int> = 0>
#endif
    constexpr auto operator()(ConvertibleToBuffer const& b) const noexcept -> ConvertibleToBuffer const*
    {
        return std::addressof(b);
    }

#if BOOST_CAPY_HAS_CONCEPTS
    /** Return an iterator to the first buffer of a sequence.

        @param bs The buffer sequence.

        @return An iterator to the first buffer of `bs`.
    */
    template<class BS>
        requires (!ConstBuffer<BS>) &&
            std::ranges::bidirectional_range<BS const> &&
            ConstBuffer<std::ranges::range_value_t<BS const>> &&
            std::convertible_to<
                std::ranges::range_reference_t<BS const>,
                const_buffer>
    constexpr auto operator()(BS const& bs) const noexcept
    {
        return std::ranges::begin(bs);
    }
#else
    template<class BS,
        std::enable_if_t<!detail::is_const_buffer<BS>::value &&
            detail::is_bidirectional_buffer_range<BS>::value, int> = 0>
    constexpr auto operator()(BS const& bs) const noexcept
    {
        return detail::adl_begin(bs);
    }
#endif
};

} // detail

/** Return an iterator to the first buffer in a sequence.

    @functionobject
*/
inline constexpr detail::buffer_sequence_begin_fn buffer_sequence_begin{};

namespace detail {

struct buffer_sequence_end_fn
{
#if BOOST_CAPY_HAS_CONCEPTS
    /** Return a pointer one past a single buffer, forming a one-element range.

        The returned pointer remains valid only while `b` stays alive.

        @param b A single buffer.

        @return A pointer one past `b`.
    */
    template<ConstBuffer ConvertibleToBuffer>
#else
    template<class ConvertibleToBuffer,
        std::enable_if_t<detail::is_const_buffer<ConvertibleToBuffer>::value, int> = 0>
#endif
    constexpr auto operator()(ConvertibleToBuffer const& b) const noexcept -> ConvertibleToBuffer const*
    {
        return std::addressof(b) + 1;
    }

#if BOOST_CAPY_HAS_CONCEPTS
    /** Return an iterator past the last buffer of a sequence.

        @param bs The buffer sequence.

        @return An iterator one past the last buffer of `bs`.
    */
    template<class BS>
        requires (!ConstBuffer<BS>) &&
            std::ranges::bidirectional_range<BS const> &&
            ConstBuffer<std::ranges::range_value_t<BS const>> &&
            std::convertible_to<
                std::ranges::range_reference_t<BS const>,
                const_buffer>
    constexpr auto operator()(BS const& bs) const noexcept
    {
        return std::ranges::end(bs);
    }
#else
    template<class BS,
        std::enable_if_t<!detail::is_const_buffer<BS>::value &&
            detail::is_bidirectional_buffer_range<BS>::value, int> = 0>
    constexpr auto operator()(BS const& bs) const noexcept
    {
        return detail::adl_end(bs);
    }
#endif
};

} // detail

/** Return an iterator past the last buffer in a sequence.

    @functionobject
*/
inline constexpr detail::buffer_sequence_end_fn buffer_sequence_end{};

#if BOOST_CAPY_HAS_CONCEPTS

/** Type recognized by the library as a _sequence_ of buffers with const access to data: either a type modelling @ref ConstBuffer or a range thereof.

    @par Semantic Requirements

    A copy-constructed buffer sequence shall refer to the same contiguous memory regions as the original.
    This can be expressed as:

    @code
    bool copy_postcondition(ConstBufferSequence auto const& x)
    {
      ConstBufferSequence auto y = x;
      return std::ranges::equal(
        buffer_sequence_begin(x), buffer_sequence_end(x),
        buffer_sequence_begin(y), buffer_sequence_end(y),
        [](const const_buffer& bx, const const_buffer& by)
        {
          return bx.data() == by.data()
              && bx.size() == by.size();
        }
      );
    }
    @endcode

    A move-constructed buffer sequence shall refer to the same contiguous memory regions
    as the original did prior to the move.

    If a type models both @ref ConstBuffer and a range thereof,
    then it is treated as @ref ConstBuffer.

    The sum of `const_buffer(b).size()` across all buffers in the
    sequence shall fit in `std::size_t` (at most `SIZE_MAX`).

    @note Function templates in this library constrained by this concept,
    such as @ref buffer_size, are often `noexcept`, so if the operations used
    to iterate over the buffer range - such as `.begin()` or the iterator API -
    throw, this results in calling `std::terminate()`.

    @see @ref const_buffer, @ref MutableBufferSequence
*/
// tag::const_buffer_sequence_concept[]
template<typename T>
concept ConstBufferSequence =
    std::copy_constructible<T> &&
    requires(T const& t)
    {
        { buffer_sequence_begin(t) } -> std::bidirectional_iterator;
        { buffer_sequence_end(t) } ->
            std::sentinel_for<decltype(buffer_sequence_begin(t))>;
        requires ConstBuffer<
            std::iter_value_t<decltype(buffer_sequence_begin(t))>>;
        requires std::convertible_to<
            std::iter_reference_t<decltype(buffer_sequence_begin(t))>,
            const_buffer>;
    };
// end::const_buffer_sequence_concept[]

/** Type recognized by the library as a _sequence_ of buffers with mutable access to data: either a type modelling @ref MutableBuffer or a range thereof.

    @par Semantic Requirements

    If a type models both @ref MutableBuffer and a range thereof,
    then it is treated as @ref MutableBuffer.

    @note A type satisfying @ref ConstBuffer is never considered to be a range of
    mutable buffers.

    @note Function templates in this library constrained by this concept,
    such as @ref buffer_size, are often `noexcept`, so if the operations used
    to iterate over the buffer range - such as `.begin()` or the iterator API -
    throw, this results in calling `std::terminate()`.

    @see @ref mutable_buffer, @ref ConstBufferSequence
*/
// tag::mutable_buffer_sequence_concept[]
template<typename T>
concept MutableBufferSequence =
    ConstBufferSequence<T> &&
    requires(T const& t)
    {
        requires MutableBuffer<
            std::iter_value_t<decltype(buffer_sequence_begin(t))>>;
        requires std::convertible_to<
            std::iter_reference_t<decltype(buffer_sequence_begin(t))>,
            mutable_buffer>;
    };
// end::mutable_buffer_sequence_concept[]

#endif // BOOST_CAPY_HAS_CONCEPTS

namespace detail {

struct buffer_size_fn
{
    // GCC 13 falsely flags reads of arr_[i].n_ in detail::buffer_array
    // when iterating here. The class uses union storage with placement
    // new for slots 0..n_-1, so reads inside this bounded loop are
    // well-defined, but the optimizer can't prove the loop bound and
    // warns. The runtime cost of value-initializing all N slots is
    // non-trivial for non-trivial value types, so we suppress instead.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
#if BOOST_CAPY_HAS_CONCEPTS
    /** Return the total byte count across all buffers in a sequence.

        Sums the `size()` of each buffer in the sequence. This differs
        from @ref buffers_count which counts the number of buffer elements.

        @pre The sum of `const_buffer(b).size()` across all buffers in
        `bs` fits in `std::size_t` (at most `SIZE_MAX`).

        @par Example
        @par !example example

        @param bs The buffer sequence.

        @return The sum of the sizes of all buffers in `bs`.
    */
    template<ConstBufferSequence CB>
#else
    template<class CB,
        std::enable_if_t<detail::is_const_buffer_sequence<CB>::value, int> = 0>
#endif
    constexpr std::size_t operator()(
        CB const& bs) const noexcept
    {
        std::size_t n = 0;
        auto const e = capy::buffer_sequence_end(bs);
        for(auto it = capy::buffer_sequence_begin(bs); it != e; ++it)
        {
            auto const s = const_buffer(*it).size();
            BOOST_CAPY_ASSERT(s <= static_cast<std::size_t>(-1) - n);
            n += s;
        }
        return n;
    }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
};

} // detail

/** Return the total byte count across all buffers in a sequence.

    @functionobject
*/
inline constexpr detail::buffer_size_fn buffer_size{};

namespace detail {

struct buffers_empty_fn
{
    // See note on buffer_size above - same union-storage false positive.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
#if BOOST_CAPY_HAS_CONCEPTS
    /** Check if a buffer sequence contains no data.

        @param bs The buffer sequence.

        @return `true` if every buffer is empty or the sequence has none.
    */
    template<ConstBufferSequence CB>
#else
    template<class CB,
        std::enable_if_t<detail::is_const_buffer_sequence<CB>::value, int> = 0>
#endif
    constexpr bool operator()(
        CB const& bs) const noexcept
    {
        auto it = buffer_sequence_begin(bs);
        auto const end_ = buffer_sequence_end(bs);
        while(it != end_)
        {
            const_buffer b(*it++);
            if(b.size() != 0)
                return false;
        }
        return true;
    }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
};

} // detail

/** Check if a buffer sequence contains no data.

    @functionobject
*/
inline constexpr detail::buffers_empty_fn buffers_empty{};

#if BOOST_CAPY_HAS_CONCEPTS
/** Return the number of buffer elements in a sequence.

    Counts the number of individual buffer objects, not bytes.
    For a single buffer, returns 1. For a range, returns the
    distance from `buffer_sequence_begin` to `buffer_sequence_end`.

    @par Exception Safety
    Calls `std::terminate` if obtaining the begin or end iterator
    throws (`buffer_sequence_begin` and `buffer_sequence_end` are
    `noexcept`); otherwise propagates exceptions thrown by iterator
    traversal.

    @param bs The buffer sequence.

    @return The number of buffers in `bs`.

    @see @ref buffer_size
*/
template<ConstBufferSequence CB>
constexpr std::size_t
buffers_count(CB const& bs)
{
    return static_cast<std::size_t>(std::ranges::distance(
        buffer_sequence_begin(bs), buffer_sequence_end(bs)));
}

/// Names `mutable_buffer` for a mutable sequence, `const_buffer` otherwise.
template<typename BS>
using buffer_type = std::conditional_t<
    MutableBufferSequence<BS>,
    mutable_buffer, const_buffer>;
#else
template<class CB,
    std::enable_if_t<detail::is_const_buffer_sequence<CB>::value, int> = 0>
constexpr std::size_t
buffers_count(CB const& bs)
{
    return static_cast<std::size_t>(std::distance(
        buffer_sequence_begin(bs), buffer_sequence_end(bs)));
}

/// Names `mutable_buffer` for a mutable sequence, `const_buffer` otherwise.
template<typename BS>
using buffer_type = std::conditional_t<
    detail::is_mutable_buffer_sequence<BS>::value,
    mutable_buffer, const_buffer>;
#endif

} // capy
} // boost

#endif
