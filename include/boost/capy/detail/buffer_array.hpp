//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_DETAIL_BUFFER_ARRAY_HPP
#define BOOST_CAPY_DETAIL_BUFFER_ARRAY_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/detail/except.hpp>
#include <boost/capy/buffers.hpp>

#include <concepts>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <new>
#include <span>
#include <type_traits>
#include <utility>

namespace boost {
namespace capy {
namespace detail {

/** A buffer sequence holding up to N buffers.

    This class template stores a fixed-capacity array of buffer
    descriptors, where the actual count can vary from 0 to N.
    It provides efficient storage for small buffer sequences
    without dynamic allocation.

    @par Example
    @code
    void process(ConstBufferSequence auto const& buffers)
    {
        detail::const_buffer_array<4> bufs(buffers);
        // use bufs.begin(), bufs.end(), bufs.to_span()
    }
    @endcode

    @tparam N Maximum number of buffers the array can hold.
    @tparam IsConst If true, holds const_buffer; otherwise mutable_buffer.
*/
template<std::size_t N, bool IsConst>
    requires (N > 0)
class buffer_array
{
public:
    /** The type of buffer stored in the array.
    */
    using value_type = std::conditional_t<IsConst, const_buffer, mutable_buffer>;

    static_assert(std::is_trivially_copyable_v<value_type>);
    static_assert(std::is_trivially_destructible_v<value_type>);

private:
    std::size_t n_ = 0;
    std::size_t size_ = 0;
    alignas(value_type) unsigned char storage_[N * sizeof(value_type)];

    value_type*
    data_ptr() noexcept
    {
        return std::launder(reinterpret_cast<value_type*>(storage_));
    }

    value_type const*
    data_ptr() const noexcept
    {
        return std::launder(reinterpret_cast<value_type const*>(storage_));
    }

    void
    emplace_next(value_type const& b) noexcept
    {
        ::new(storage_ + n_ * sizeof(value_type)) value_type(b);
        ++n_;
        BOOST_CAPY_ASSERT(b.size() <= static_cast<std::size_t>(-1) - size_);
        size_ += b.size();
    }

public:
    /** Construct a default instance.

        Constructs an empty buffer array.
    */
    buffer_array() noexcept = default;

    /** Construct a copy.
    */
    buffer_array(buffer_array const& other) noexcept
        : n_(other.n_)
        , size_(other.size_)
    {
        if(n_ != 0)
            std::memcpy(storage_, other.storage_, n_ * sizeof(value_type));
    }

    /** Construct from a single buffer.

        @param b The buffer to store.
    */
    buffer_array(value_type const& b) noexcept
    {
        if(b.size() != 0)
            emplace_next(b);
    }

    /** Construct from a buffer sequence.

        Copies up to N buffer descriptors from the source
        sequence into the internal array. If the sequence
        contains more than N non-empty buffers, excess
        buffers are silently ignored.

        @param bs The buffer sequence to copy from.
    */
    template<class BS>
        requires (!std::same_as<std::remove_cvref_t<BS>, buffer_array>)
            && (!std::same_as<std::remove_cvref_t<BS>, value_type>)
            && (IsConst ? ConstBufferSequence<BS> : MutableBufferSequence<BS>)
    buffer_array(BS const& bs) noexcept
    {
        auto it = capy::buffer_sequence_begin(bs);
        auto const last = capy::buffer_sequence_end(bs);
        while(it != last && n_ < N)
        {
            value_type b(*it);
            if(b.size() != 0)
                emplace_next(b);
            ++it;
        }
    }

    /** Construct from a buffer sequence with descriptor-count checking.

        Copies buffer descriptors from the source sequence
        into the internal array.

        @pre The sum of the retained buffers' byte sizes fits in
        `std::size_t`.

        @param bs The buffer sequence to copy from.

        @throws std::length_error if the sequence contains
        more than N non-empty buffers.
    */
    template<class BS>
        requires (IsConst ? ConstBufferSequence<BS> : MutableBufferSequence<BS>)
    buffer_array(std::in_place_t, BS const& bs)
    {
        auto it = capy::buffer_sequence_begin(bs);
        auto const last = capy::buffer_sequence_end(bs);
        while(it != last)
        {
            value_type b(*it);
            if(b.size() != 0)
            {
                if(n_ >= N)
                    detail::throw_length_error();
                emplace_next(b);
            }
            ++it;
        }
    }

    /** Construct from an iterator range.

        Copies up to N non-empty buffer descriptors from the
        range `[first, last)`. If the range contains more than
        N non-empty buffers, excess buffers are silently ignored.

        @param first Iterator to the first buffer descriptor.
        @param last Sentinel past the last buffer descriptor.
    */
    template<std::input_iterator It, std::sentinel_for<It> S>
        requires std::constructible_from<value_type, std::iter_reference_t<It>>
    buffer_array(It first, S last) noexcept
    {
        while(first != last && n_ < N)
        {
            value_type b(*first);
            if(b.size() != 0)
                emplace_next(b);
            ++first;
        }
    }

    /** Construct from an iterator range with descriptor-count checking.

        Copies all non-empty buffer descriptors from the range
        `[first, last)` into the internal array.

        @pre The sum of the retained buffers' byte sizes fits in
        `std::size_t`.

        @param first Iterator to the first buffer descriptor.
        @param last Sentinel past the last buffer descriptor.

        @throws std::length_error if the range contains more
        than N non-empty buffers.
    */
    template<std::input_iterator It, std::sentinel_for<It> S>
        requires std::constructible_from<value_type, std::iter_reference_t<It>>
    buffer_array(std::in_place_t, It first, S last)
    {
        while(first != last)
        {
            value_type b(*first);
            if(b.size() != 0)
            {
                if(n_ >= N)
                    detail::throw_length_error();
                emplace_next(b);
            }
            ++first;
        }
    }

    /** Destructor.
    */
    ~buffer_array() = default;

    /** Assign by copying.
    */
    buffer_array&
    operator=(buffer_array const& other) noexcept
    {
        if(this != &other)
        {
            n_ = other.n_;
            size_ = other.size_;
            if(n_ != 0)
                std::memcpy(storage_, other.storage_, n_ * sizeof(value_type));
        }
        return *this;
    }

    /** Return an iterator to the beginning.
    */
    value_type*
    begin() noexcept
    {
        return data_ptr();
    }

    /** Return an iterator to the beginning.
    */
    value_type const*
    begin() const noexcept
    {
        return data_ptr();
    }

    /** Return an iterator to the end.
    */
    value_type*
    end() noexcept
    {
        return data_ptr() + n_;
    }

    /** Return an iterator to the end.
    */
    value_type const*
    end() const noexcept
    {
        return data_ptr() + n_;
    }

    /** Return a span of the buffers.
    */
    std::span<value_type>
    to_span() noexcept
    {
        return { data_ptr(), n_ };
    }

    /** Return a span of the buffers.
    */
    std::span<value_type const>
    to_span() const noexcept
    {
        return { data_ptr(), n_ };
    }

    /** Conversion to mutable span.
    */
    operator std::span<value_type>() noexcept
    {
        return { data_ptr(), n_ };
    }

    /** Conversion to const span.
    */
    operator std::span<value_type const>() const noexcept
    {
        return { data_ptr(), n_ };
    }

    /** Return the total byte count in O(1).
    */
    std::size_t
    byte_size() const noexcept
    {
        return size_;
    }
};

/** Alias for buffer_array holding const_buffer.

    @tparam N Maximum number of buffers.
*/
template<std::size_t N>
using const_buffer_array = buffer_array<N, true>;

/** Alias for buffer_array holding mutable_buffer.

    @tparam N Maximum number of buffers.
*/
template<std::size_t N>
using mutable_buffer_array = buffer_array<N, false>;

} // namespace detail
} // namespace capy
} // namespace boost

#endif
