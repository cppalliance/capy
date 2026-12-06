//
// Copyright (c) 2026 Steve Gerbino
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_BUFFERS_BUFFERS_ITERATOR_HPP
#define BOOST_CAPY_BUFFERS_BUFFERS_ITERATOR_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/buffers.hpp>

#if BOOST_CAPY_CXX_VERSION >= 202002L
# include <compare>
#endif
#include <cstddef>
#include <iterator>
#if BOOST_CAPY_HAS_CONCEPTS
# include <ranges>
#endif
#include <type_traits>
#include <utility>

namespace boost {
namespace capy {

namespace detail {

#if BOOST_CAPY_HAS_CONCEPTS

// Walking back from the end needs an end iterator, not a sentinel
template<class T>
concept common_buffer_sequence =
    ConstBufferSequence<T> &&
    (ConstBuffer<T> || (
        std::ranges::bidirectional_range<T const> &&
        std::ranges::common_range<T const>));

template<class T>
concept byte_like =
    !std::is_volatile_v<T> && (
        std::same_as<std::remove_const_t<T>, char> ||
        std::same_as<std::remove_const_t<T>, unsigned char> ||
        std::same_as<std::remove_const_t<T>, signed char> ||
        std::same_as<std::remove_const_t<T>, std::byte>
#ifdef __cpp_char8_t
        || std::same_as<std::remove_const_t<T>, char8_t>
#endif
    );

#else

template<class T, class = void>
struct is_common_buffer_range : std::false_type {};

template<class T>
struct is_common_buffer_range<T, std::void_t<
    decltype(adl_begin(std::declval<T const&>())),
    decltype(adl_end(std::declval<T const&>()))>>
    : std::conjunction<
        is_bidirectional_buffer_range<T const>,
        std::is_same<
            decltype(adl_begin(std::declval<T const&>())),
            decltype(adl_end(std::declval<T const&>()))>> {};

template<class T>
struct is_common_buffer_sequence : std::conjunction<
    is_const_buffer_sequence<T>,
    std::disjunction<
        is_const_buffer<T>,
        is_common_buffer_range<T>>> {};

template<class T, class U = std::remove_const_t<T>>
struct is_byte_like : std::integral_constant<bool,
    !std::is_volatile_v<T> && (
        std::is_same_v<U, char> ||
        std::is_same_v<U, unsigned char> ||
        std::is_same_v<U, signed char> ||
        std::is_same_v<U, std::byte>
#ifdef __cpp_char8_t
        || std::is_same_v<U, char8_t>
#endif
    )> {};

#endif

} // detail

#if BOOST_CAPY_HAS_CONCEPTS
# define BOOST_CAPY_ITER_REQUIRES \
    requires detail::common_buffer_sequence<BufferSequence> && \
        detail::byte_like<ByteType>
#else
# define BOOST_CAPY_ITER_REQUIRES
#endif

/** Iterate over the bytes of a buffer sequence as one continuous run.

    A buffer sequence stores its bytes in several separate regions.
    This iterator presents them as one run of bytes. Standard
    algorithms such as `std::search` can then scan across the
    boundaries between buffers without first copying the data into
    contiguous storage. Empty buffers in the sequence are skipped.

    The iterator provides the random access operations and tag. It does
    not meet the constant time requirement of a random access iterator.

    The iterator dereferences to `ByteType&` for a
    @ref MutableBufferSequence when `ByteType` is non-const, and to
    `std::remove_const_t<ByteType> const&` otherwise.

    Moving by `n` bytes walks the underlying buffers. The operators that
    move by an integer are linear in the number of buffers crossed.
    These are `operator+=`, `operator-=`, `operator+`, `operator-` with
    an integer, and `operator[]`. Comparison and the difference of two
    iterators are constant time.

    @pre The buffer sequence and the memory it refers to outlive every
    iterator obtained from it.
    @pre The sequence's buffers are not changed, and its iterators are
    not invalidated, while an iterator obtained from it is in use.
    @pre Iterators compared or subtracted come from the same sequence.

    @par Example
    @code
    std::array<capy::const_buffer, 2> bufs{
        capy::make_buffer(std::string_view("GET / HTTP/1.1\r")),
        capy::make_buffer(std::string_view("\n\r\nbody")) };

    // Find the end of the header, which spans both buffers
    char const crlfcrlf[] = "\r\n\r\n";
    auto it = std::search(
        capy::buffers_begin(bufs), capy::buffers_end(bufs),
        crlfcrlf, crlfcrlf + 4);
    std::size_t header_size = it - capy::buffers_begin(bufs) + 4;
    @endcode

    @tparam BufferSequence The buffer sequence type. It must be a single
    buffer, or a range of buffers whose begin and end have the same type.

    @tparam ByteType The byte type presented by the iterator. Must be
    non-volatile and, after removing `const`, one of `char`,
    `unsigned char`, `signed char`, `std::byte`, or `char8_t` (when
    available).

    @see @ref buffers_begin, @ref buffers_end,
    @ref buffer_sequence_begin
*/
template<
    class BufferSequence,
    class ByteType = char
#if !BOOST_CAPY_HAS_CONCEPTS
    , class = std::enable_if_t<
        detail::is_common_buffer_sequence<BufferSequence>::value &&
        detail::is_byte_like<ByteType>::value>
#endif
>
BOOST_CAPY_ITER_REQUIRES
class buffers_iterator
{
    using sequence_iterator = decltype(
        buffer_sequence_begin(std::declval<BufferSequence const&>()));
    using buffer_type = capy::buffer_type<BufferSequence>;
    using raw_byte_type = std::remove_const_t<ByteType>;
#if BOOST_CAPY_HAS_CONCEPTS
    using byte_type = std::conditional_t<
        MutableBufferSequence<BufferSequence> && !std::is_const_v<ByteType>,
        raw_byte_type,
        raw_byte_type const>;
#else
    using byte_type = std::conditional_t<
        detail::is_mutable_buffer_sequence<BufferSequence>::value && !std::is_const_v<ByteType>,
        raw_byte_type,
        raw_byte_type const>;
#endif

    buffer_type current_buffer_{};
    std::size_t current_buffer_position_ = 0;
    sequence_iterator current_{};
    sequence_iterator end_{};
    std::size_t position_ = 0;

    // Move to the next non-empty buffer, or to the end of the sequence
    void
    skip_forward() noexcept
    {
        while(current_ != end_)
        {
            current_buffer_ = buffer_type(*current_);
            if(current_buffer_.size() > 0)
                return;
            ++current_;
        }
        current_buffer_ = {};
    }

    // Move to the previous non-empty buffer, positioned past its last byte
    void
    skip_backward() noexcept
    {
        do
        {
            --current_;
            current_buffer_ = buffer_type(*current_);
        }
        while(current_buffer_.size() == 0);
        current_buffer_position_ = current_buffer_.size();
    }

    void
    advance_forward(std::size_t left) noexcept
    {
        while(left > 0)
        {
            std::size_t const avail =
                current_buffer_.size() - current_buffer_position_;
            if(left < avail)
            {
                current_buffer_position_ += left;
                position_ += left;
                return;
            }
            left -= avail;
            position_ += avail;
            ++current_;
            current_buffer_position_ = 0;
            skip_forward();
        }
    }

    void
    advance_backward(std::size_t left) noexcept
    {
        while(left > 0)
        {
            if(left <= current_buffer_position_)
            {
                current_buffer_position_ -= left;
                position_ -= left;
                return;
            }
            left -= current_buffer_position_;
            position_ -= current_buffer_position_;
            skip_backward();
        }
    }

    void
    advance(std::ptrdiff_t n) noexcept
    {
        if(n >= 0)
            advance_forward(static_cast<std::size_t>(n));
        else
            advance_backward(std::size_t{0} - static_cast<std::size_t>(n));
    }

public:
    /// The signed type of the distance between two iterators.
    using difference_type = std::ptrdiff_t;

    /// The type of the bytes the iterator visits.
    using value_type = raw_byte_type;

    /// The type returned by `operator->`.
    using pointer = byte_type*;

    /// The type returned by `operator*`.
    using reference = byte_type&;

    /// The iterator category.
    using iterator_category = std::random_access_iterator_tag;

    /// Construct a singular iterator.
    buffers_iterator() = default;

    /** Return an iterator to the first byte of a buffer sequence.

        @param bs The buffer sequence. It must outlive the iterator.

        @return An iterator to the first byte, or the end iterator if
        the sequence holds no bytes.
    */
    static
    buffers_iterator
    begin(BufferSequence const& bs) noexcept
    {
        buffers_iterator it;
        it.current_ = buffer_sequence_begin(bs);
        it.end_ = buffer_sequence_end(bs);
        it.skip_forward();
        return it;
    }

    static
    buffers_iterator
    begin(BufferSequence const&&) = delete;

    /** Return an iterator past the last byte of a buffer sequence.

        @param bs The buffer sequence. It must outlive the iterator.

        @return The end iterator.
    */
    static
    buffers_iterator
    end(BufferSequence const& bs) noexcept
    {
        buffers_iterator it;
        it.current_ = buffer_sequence_end(bs);
        it.end_ = it.current_;
        it.position_ = buffer_size(bs);
        return it;
    }

    static
    buffers_iterator
    end(BufferSequence const&&) = delete;

    /** Return a reference to the current byte.

        @pre The iterator is not singular and is not the end iterator.

        @return A reference to the current byte.
    */
    reference
    operator*() const noexcept
    {
        return static_cast<pointer>(
            current_buffer_.data())[current_buffer_position_];
    }

    /** Return a pointer to the current byte.

        @pre The iterator is not singular and is not the end iterator.

        @return A pointer to the current byte.
    */
    pointer
    operator->() const noexcept
    {
        return &**this;
    }

    /** Return a reference to the byte `n` positions away.

        @par Complexity
        Linear in the number of buffers crossed.

        @pre `*this + n` is within `[begin, end)` of the sequence.

        @param n The offset from this iterator, in bytes.

        @return A reference to the byte at `*this + n`.
    */
    reference
    operator[](difference_type n) const noexcept
    {
        return *(*this + n);
    }

    /** Advance to the next byte.

        @pre The iterator is not singular and is not the end iterator.

        @return A reference to `*this`.
    */
    buffers_iterator&
    operator++() noexcept
    {
        ++position_;
        if(++current_buffer_position_ < current_buffer_.size())
            return *this;
        ++current_;
        current_buffer_position_ = 0;
        skip_forward();
        return *this;
    }

    /** Advance to the next byte, returning the previous position.

        @pre The iterator is not singular and is not the end iterator.

        @return A copy of the iterator before advancing.
    */
    buffers_iterator
    operator++(int) noexcept
    {
        auto tmp = *this;
        ++*this;
        return tmp;
    }

    /** Move back to the previous byte.

        @pre The iterator is not singular and does not equal `begin`.

        @return A reference to `*this`.
    */
    buffers_iterator&
    operator--() noexcept
    {
        advance(-1);
        return *this;
    }

    /** Move back to the previous byte, returning the previous position.

        @pre The iterator is not singular and does not equal `begin`.

        @return A copy of the iterator before moving back.
    */
    buffers_iterator
    operator--(int) noexcept
    {
        auto tmp = *this;
        --*this;
        return tmp;
    }

    /** Move by `n` bytes.

        @par Complexity
        Linear in the number of buffers crossed.

        @pre The iterator is not singular and `*this + n` lies within
        `[begin, end]` of the sequence.

        @param n The number of bytes to move; negative moves backward.

        @return A reference to `*this`.
    */
    buffers_iterator&
    operator+=(difference_type n) noexcept
    {
        advance(n);
        return *this;
    }

    /** Move back by `n` bytes.

        @par Complexity
        Linear in the number of buffers crossed.

        @pre The iterator is not singular and `*this - n` lies within
        `[begin, end]` of the sequence.

        @param n The number of bytes to move back.

        @return A reference to `*this`.
    */
    buffers_iterator&
    operator-=(difference_type n) noexcept
    {
        if(n >= 0)
            advance_backward(static_cast<std::size_t>(n));
        else
            advance_forward(std::size_t{0} - static_cast<std::size_t>(n));
        return *this;
    }

    /// Return an iterator `n` bytes after `it`.
    friend
    buffers_iterator
    operator+(buffers_iterator it, difference_type n) noexcept
    {
        it += n;
        return it;
    }

    /// Return an iterator `n` bytes after `it`.
    friend
    buffers_iterator
    operator+(difference_type n, buffers_iterator it) noexcept
    {
        it += n;
        return it;
    }

    /// Return an iterator `n` bytes before `it`.
    friend
    buffers_iterator
    operator-(buffers_iterator it, difference_type n) noexcept
    {
        it -= n;
        return it;
    }

    /// Return the number of bytes from `b` to `a`.
    friend
    difference_type
    operator-(
        buffers_iterator const& a,
        buffers_iterator const& b) noexcept
    {
        if(a.position_ >= b.position_)
            return static_cast<difference_type>(a.position_ - b.position_);
        return -static_cast<difference_type>(
            b.position_ - a.position_ - 1) - 1;
    }

    /// Test whether two iterators refer to the same byte.
    friend
    bool
    operator==(
        buffers_iterator const& a,
        buffers_iterator const& b) noexcept
    {
        return a.position_ == b.position_;
    }

#if BOOST_CAPY_CXX_VERSION >= 202002L
    /// Order two iterators by byte position.
    friend
    std::strong_ordering
    operator<=>(
        buffers_iterator const& a,
        buffers_iterator const& b) noexcept
    {
        return a.position_ <=> b.position_;
    }
#else
    friend
    bool
    operator!=(
        buffers_iterator const& a,
        buffers_iterator const& b) noexcept
    {
        return a.position_ != b.position_;
    }

    friend
    bool
    operator<(
        buffers_iterator const& a,
        buffers_iterator const& b) noexcept
    {
        return a.position_ < b.position_;
    }

    friend
    bool
    operator<=(
        buffers_iterator const& a,
        buffers_iterator const& b) noexcept
    {
        return a.position_ <= b.position_;
    }

    friend
    bool
    operator>(
        buffers_iterator const& a,
        buffers_iterator const& b) noexcept
    {
        return a.position_ > b.position_;
    }

    friend
    bool
    operator>=(
        buffers_iterator const& a,
        buffers_iterator const& b) noexcept
    {
        return a.position_ >= b.position_;
    }
#endif
};

#undef BOOST_CAPY_ITER_REQUIRES

#if BOOST_CAPY_HAS_CONCEPTS
/** Return an iterator to the first byte of a buffer sequence.

    @param bs The buffer sequence. It must outlive the iterator.

    @return An iterator to the first byte of `bs`.

    @see @ref buffers_iterator, @ref buffers_end
*/
template<detail::common_buffer_sequence BufferSequence>
#else
template<class BufferSequence,
    std::enable_if_t<
        detail::is_common_buffer_sequence<BufferSequence>::value, int> = 0>
#endif
buffers_iterator<BufferSequence>
buffers_begin(BufferSequence const& bs) noexcept
{
    return buffers_iterator<BufferSequence>::begin(bs);
}

#if BOOST_CAPY_HAS_CONCEPTS
/// Rejects a temporary sequence, since the iterator would dangle.
template<detail::common_buffer_sequence BufferSequence>
#else
template<class BufferSequence,
    std::enable_if_t<
        detail::is_common_buffer_sequence<BufferSequence>::value, int> = 0>
#endif
buffers_iterator<BufferSequence>
buffers_begin(BufferSequence const&& bs) = delete;

#if BOOST_CAPY_HAS_CONCEPTS
/** Return an iterator past the last byte of a buffer sequence.

    @param bs The buffer sequence. It must outlive the iterator.

    @return The end iterator for `bs`.

    @see @ref buffers_iterator, @ref buffers_begin
*/
template<detail::common_buffer_sequence BufferSequence>
#else
template<class BufferSequence,
    std::enable_if_t<
        detail::is_common_buffer_sequence<BufferSequence>::value, int> = 0>
#endif
buffers_iterator<BufferSequence>
buffers_end(BufferSequence const& bs) noexcept
{
    return buffers_iterator<BufferSequence>::end(bs);
}

#if BOOST_CAPY_HAS_CONCEPTS
/// Rejects a temporary sequence, since the iterator would dangle.
template<detail::common_buffer_sequence BufferSequence>
#else
template<class BufferSequence,
    std::enable_if_t<
        detail::is_common_buffer_sequence<BufferSequence>::value, int> = 0>
#endif
buffers_iterator<BufferSequence>
buffers_end(BufferSequence const&& bs) = delete;

} // capy
} // boost

#endif
