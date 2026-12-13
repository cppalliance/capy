//
// Copyright (c) 2023 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Steve Gerbino
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_BUFFERS_BUFFERS_FRONT_HPP
#define BOOST_CAPY_BUFFERS_BUFFERS_FRONT_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/buffers.hpp>
#include <type_traits>

namespace boost {
namespace capy {

// MrDocs 0.8.0 flags this object as `buffers_front: variable is
// undocumented`, as it does the other five buffer CPOs
// (buffer_sequence_begin, buffer_sequence_end, buffer_size, buffers_empty,
// buffer_copy). The finding is grandfathered in doc/lint/baseline.json.
// Silencing it buys nothing: on the synthesised overload page MrDocs renders
// neither the record-level docstring below nor one attached to the variable,
// so any docstring that clears the warning is invisible to readers. It
// would be a second, dead copy of this prose. Verified twice against the built site.
/** Return the first buffer in a sequence.

    @functionobject
*/
inline constexpr struct buffers_front_fn
{
#if BOOST_CAPY_HAS_CONCEPTS
    /** Return the first mutable buffer, or an empty buffer.

        Does not skip empty buffers in `bs`: if the first element has
        zero size, that element is returned. The returned buffer does
        not own the underlying memory, which must outlive it.

        @param bs The buffer sequence to inspect.

        @return The first buffer in `bs`, or a default-constructed empty
        buffer if `bs` contains no elements.

        @see @ref buffers_empty, @ref buffer_sequence_begin
    */
    template<MutableBufferSequence MB>
#else
    template<class MB,
        std::enable_if_t<detail::is_mutable_buffer_sequence<MB>::value, int> = 0>
#endif
    constexpr mutable_buffer
    operator()(
        MB const& bs) const noexcept
    {
        auto const it = buffer_sequence_begin(bs);
        if(it != buffer_sequence_end(bs))
            return *it;
        return {};
    }

#if BOOST_CAPY_HAS_CONCEPTS
    /** Return the first const buffer, or an empty buffer.

        Does not skip empty buffers in `bs`: if the first element has
        zero size, that element is returned. The returned buffer does
        not own the underlying memory, which must outlive it.

        @param bs The buffer sequence to inspect.

        @return The first buffer in `bs`, or a default-constructed empty
        buffer if `bs` contains no elements.

        @see @ref buffers_empty, @ref buffer_sequence_begin
    */
    template<ConstBufferSequence CB>
#else
    template<class CB,
        std::enable_if_t<
            detail::is_const_buffer_sequence<CB>::value &&
            !detail::is_mutable_buffer_sequence<CB>::value, int> = 0>
#endif
    constexpr const_buffer
    operator()(
        CB const& bs) const noexcept
    {
        auto const it = buffer_sequence_begin(bs);
        if(it != buffer_sequence_end(bs))
            return *it;
        return {};
    }
} const buffers_front{};

} // capy
} // boost

#endif
