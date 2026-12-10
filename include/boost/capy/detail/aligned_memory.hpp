//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_DETAIL_ALIGNED_MEMORY_HPP
#define BOOST_CAPY_DETAIL_ALIGNED_MEMORY_HPP

#include <boost/capy/detail/config.hpp>

#include <cstddef>
#include <new>

namespace boost {
namespace capy {
namespace detail {

constexpr std::size_t
align_up(std::size_t offset, std::size_t align) noexcept
{
    return (offset + align - 1) & ~(align - 1);
}

constexpr std::size_t
max_align(std::size_t a, std::size_t b) noexcept
{
    return a > b ? a : b;
}

/** The alignment capy requests for every coroutine frame.

    The compiler assumes a frame's `operator new` returns memory
    aligned to `__STDCPP_DEFAULT_NEW_ALIGNMENT__`. On some targets,
    such as MSVC and Apple arm64, that is 16 while
    `alignof(std::max_align_t)` is only 8.
*/
inline constexpr std::size_t frame_alignment = max_align(
    __STDCPP_DEFAULT_NEW_ALIGNMENT__, alignof(std::max_align_t));

inline void*
aligned_allocate(std::size_t size, std::size_t align)
{
    if(align > __STDCPP_DEFAULT_NEW_ALIGNMENT__)
        return ::operator new(size, std::align_val_t{align});
    return ::operator new(size);
}

inline void
aligned_deallocate(void* p, std::size_t align) noexcept
{
    if(align > __STDCPP_DEFAULT_NEW_ALIGNMENT__)
        ::operator delete(p, std::align_val_t{align});
    else
        ::operator delete(p);
}

} // namespace detail
} // namespace capy
} // namespace boost

#endif
