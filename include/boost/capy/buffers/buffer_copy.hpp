//
// Copyright (c) 2023 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_BUFFERS_BUFFER_COPY_HPP
#define BOOST_CAPY_BUFFERS_BUFFER_COPY_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/buffers.hpp>
#include <cstring>
#include <type_traits>
#include <utility>

namespace boost {
namespace capy {

namespace detail {

struct buffer_copy_fn
{
#if BOOST_CAPY_HAS_CONCEPTS
    /** Copy the contents of a buffer sequence into another buffer sequence.

        Copies bytes from the constant buffer sequence `src` into the
        mutable buffer sequence `dest`, stopping when any limit is
        reached. The count copied is the smallest of
        `buffer_size(dest)`, `buffer_size(src)`, and `at_most`.

        @pre The memory regions of `dest` and `src` do not overlap.

        @param dest The destination buffer sequence.

        @param src The source buffer sequence.

        @param at_most The maximum bytes to copy. Default copies all
        available.

        @return The number of bytes copied.

        @see @ref buffer_size, @ref ConstBufferSequence, @ref MutableBufferSequence
    */
    template<
        MutableBufferSequence MB,
        ConstBufferSequence CB>
#else
    template<
        class MB,
        class CB,
        std::enable_if_t<
            detail::is_mutable_buffer_sequence<MB>::value &&
            detail::is_const_buffer_sequence<CB>::value, int> = 0>
#endif
    std::size_t
    operator()(
        MB const& dest,
        CB const& src,
        std::size_t at_most = std::size_t(-1)) const noexcept
    {
        std::size_t total = 0;
        std::size_t pos0 = 0;
        std::size_t pos1 = 0;
        auto const end0 = buffer_sequence_end(src);
        auto const end1 = buffer_sequence_end(dest);
        auto it0 = buffer_sequence_begin(src);
        auto it1 = buffer_sequence_begin(dest);
        while(
            total < at_most &&
            it0 != end0 &&
            it1 != end1)
        {
            const_buffer b0 = *it0;
            mutable_buffer b1 = *it1;
            b0 += pos0;
            b1 += pos1;
            std::size_t const amount =
            [&]
            {
                std::size_t n = b0.size();
                if( n > b1.size())
                    n = b1.size();
                if( n > at_most - total)
                    n = at_most - total;
                if(n != 0)
                    std::memcpy(
                        b1.data(),
                        b0.data(),
                        n);
                return n;
            }();
            total += amount;
            if(amount == b1.size())
            {
                ++it1;
                pos1 = 0;
            }
            else
            {
                pos1 += amount;
            }
            if(amount == b0.size())
            {
                ++it0;
                pos0 = 0;
            }
            else
            {
                pos0 += amount;
            }
        }
        return total;
    }
};

} // detail

/** Copy the contents of a buffer sequence into another buffer sequence.

    @functionobject
*/
inline constexpr detail::buffer_copy_fn buffer_copy{};

} // capy
} // boost

#endif
