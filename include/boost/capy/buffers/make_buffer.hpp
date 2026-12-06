//
// Copyright (c) 2023 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_BUFFERS_MAKE_BUFFER_HPP
#define BOOST_CAPY_BUFFERS_MAKE_BUFFER_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/buffers.hpp>
#include <cstddef>
#include <iterator>
#if BOOST_CAPY_HAS_CONCEPTS
# include <ranges>
#endif
#include <string_view>
#include <type_traits>

BOOST_CAPY_MSVC_WARNING_PUSH
BOOST_CAPY_MSVC_WARNING_DISABLE(4459)

namespace boost {
namespace capy {

#if BOOST_CAPY_HAS_CONCEPTS
/** Return the buffer unchanged.

    @param b The buffer to return.
    @return A `mutable_buffer` referring to the same storage.
*/
template<MutableBuffer B>
#else
template<class B,
    std::enable_if_t<detail::is_mutable_buffer<B>::value, int> = 0>
#endif
[[nodiscard]] constexpr
mutable_buffer
make_buffer(
    B const& b) noexcept
{
    return b;
}

#if BOOST_CAPY_HAS_CONCEPTS
/** Return the buffer, clamped to a maximum size.

    The result's size is the smaller of `b.size()` and `max_size`.

    @param b The buffer to return.
    @param max_size The maximum size, in bytes, of the result.
    @return A buffer referring to the storage of `b`.
*/
template<MutableBuffer B>
#else
template<class B,
    std::enable_if_t<detail::is_mutable_buffer<B>::value, int> = 0>
#endif
[[nodiscard]] constexpr
mutable_buffer
make_buffer(
    B const& b,
    std::size_t max_size) noexcept
{
    mutable_buffer mb(b);
    return mutable_buffer(
        mb.data(),
        mb.size() < max_size ? mb.size() : max_size);
}

/** Return a buffer referring to a region of memory.

    @param data A pointer to the start of the region. The region
        must outlive the returned buffer.
    @param size The size of the region, in bytes.
    @return A buffer referring to `[data, data + size)`.
*/
[[nodiscard]] constexpr
mutable_buffer
make_buffer(
    void* data,
    std::size_t size) noexcept
{
    return mutable_buffer(data, size);
}

/** Return a buffer referring to a region of memory, clamped to a maximum size.

    The result's size is the smaller of `size` and `max_size`.

    @param data A pointer to the start of the region. The region
        must outlive the returned buffer.
    @param size The size of the region, in bytes.
    @param max_size The maximum size, in bytes, of the result.
    @return A buffer referring to `data`.
*/
[[nodiscard]] constexpr
mutable_buffer
make_buffer(
    void* data,
    std::size_t size,
    std::size_t max_size) noexcept
{
    return mutable_buffer(
        data,
        size < max_size ? size : max_size);
}

#if BOOST_CAPY_HAS_CONCEPTS
/** Return the buffer unchanged.

    @param b The buffer to return.
    @return A `const_buffer` referring to the same storage.
*/
template<ConstBuffer B>
#else
template<class B,
    std::enable_if_t<detail::is_const_buffer<B>::value &&
        !detail::is_mutable_buffer<B>::value, int> = 0>
#endif
[[nodiscard]] constexpr
const_buffer
make_buffer(
    B const& b) noexcept
{
    return b;
}

#if BOOST_CAPY_HAS_CONCEPTS
/** Return the buffer, clamped to a maximum size.

    The result's size is the smaller of `b.size()` and `max_size`.

    @param b The buffer to return.
    @param max_size The maximum size, in bytes, of the result.
    @return A buffer referring to the storage of `b`.
*/
template<ConstBuffer B>
#else
template<class B,
    std::enable_if_t<detail::is_const_buffer<B>::value &&
        !detail::is_mutable_buffer<B>::value, int> = 0>
#endif
[[nodiscard]] constexpr
const_buffer
make_buffer(
    B const& b,
    std::size_t max_size) noexcept
{
    const_buffer cb(b);
    return const_buffer(
        cb.data(),
        cb.size() < max_size ? cb.size() : max_size);
}

/** Return a buffer referring to a region of memory.

    @param data A pointer to the start of the region. The region
        must outlive the returned buffer.
    @param size The size of the region, in bytes.
    @return A buffer referring to `[data, data + size)`.
*/
[[nodiscard]] constexpr
const_buffer
make_buffer(
    void const* data,
    std::size_t size) noexcept
{
    return const_buffer(data, size);
}

/** Return a buffer referring to a region of memory, clamped to a maximum size.

    The result's size is the smaller of `size` and `max_size`.

    @param data A pointer to the start of the region. The region
        must outlive the returned buffer.
    @param size The size of the region, in bytes.
    @param max_size The maximum size, in bytes, of the result.
    @return A buffer referring to `data`.
*/
[[nodiscard]] constexpr
const_buffer
make_buffer(
    void const* data,
    std::size_t size,
    std::size_t max_size) noexcept
{
    return const_buffer(
        data,
        size < max_size ? size : max_size);
}

// std::basic_string_view

/** Return a buffer from a `std::basic_string_view`.

    The result's size, in bytes, is `data.size() * sizeof(CharT)`.
    When `data` is empty, the returned buffer has `data() == nullptr`
    and `size() == 0`.

    @param data The view whose characters are referenced. The
        underlying storage must outlive the returned buffer.
    @return A buffer referring to the view's storage.
*/
template<class CharT, class Traits>
[[nodiscard]] constexpr
const_buffer
make_buffer(
    std::basic_string_view<CharT, Traits> data) noexcept
{
    return const_buffer(
        data.size() ? data.data() : nullptr,
        data.size() * sizeof(CharT));
}

/** Return a buffer from a `std::basic_string_view`, clamped to a maximum size.

    The result's size is the smaller of `data.size() * sizeof(CharT)`
    and `max_size`.

    @param data The view whose characters are referenced. The
        underlying storage must outlive the returned buffer.
    @param max_size The maximum size, in bytes, of the result.
    @return A buffer referring to the view's storage.
*/
template<class CharT, class Traits>
[[nodiscard]] constexpr
const_buffer
make_buffer(
    std::basic_string_view<CharT, Traits> data,
    std::size_t max_size) noexcept
{
    return const_buffer(
        data.size() ? data.data() : nullptr,
        data.size() * sizeof(CharT) < max_size
            ? data.size() * sizeof(CharT) : max_size);
}

// Contiguous ranges

namespace detail {

#if BOOST_CAPY_HAS_CONCEPTS

template<class T>
concept non_buffer_contiguous_range =
    std::ranges::contiguous_range<T> &&
    std::ranges::sized_range<T> &&
    !ConstBuffer<std::remove_cvref_t<T>> &&
    std::is_trivially_copyable_v<std::ranges::range_value_t<T>> &&
    !std::is_volatile_v<std::remove_reference_t<
        std::ranges::range_reference_t<T>>>;

template<class T>
concept mutable_contiguous_range =
    non_buffer_contiguous_range<T> &&
    !std::is_const_v<std::remove_reference_t<
        std::ranges::range_reference_t<T>>>;

template<class T>
concept const_contiguous_range =
    non_buffer_contiguous_range<T> &&
    std::is_const_v<std::remove_reference_t<
        std::ranges::range_reference_t<T>>>;

#else

template<class T>
struct is_basic_string_view : std::false_type {};

template<class CharT, class Traits>
struct is_basic_string_view<std::basic_string_view<CharT, Traits>>
    : std::true_type {};

template<class T, class = void>
struct contiguous_range_traits
{
    static constexpr bool ok = false;
    static constexpr bool is_const = false;
    using value_type = void;
};

template<class T>
struct contiguous_range_traits<T, std::void_t<
    decltype(std::data(std::declval<T&>())),
    decltype(std::size(std::declval<T&>()))>>
{
    using raw_elem = std::remove_pointer_t<
        decltype(std::data(std::declval<T&>()))>;
    using no_cvref = std::remove_cv_t<std::remove_reference_t<T>>;
    static constexpr bool ok =
        !is_const_buffer<no_cvref>::value &&
        !is_basic_string_view<no_cvref>::value &&
        std::is_trivially_copyable_v<std::remove_cv_t<raw_elem>> &&
        !std::is_volatile_v<raw_elem>;
    static constexpr bool is_const = std::is_const_v<raw_elem>;
    using value_type = std::remove_cv_t<raw_elem>;
};

#endif

} // detail

#if BOOST_CAPY_HAS_CONCEPTS
/** Return a buffer from a mutable contiguous range.

    Accepts any sized, contiguous range of trivially-copyable,
    non-const, non-volatile elements, whether passed as an lvalue or
    a temporary. That includes `std::vector`, `std::array`,
    `std::string`, `std::span`, `boost::span`, and built-in arrays.
    The returned buffer refers to the range's storage, which must
    outlive the buffer. Its size, in bytes, is
    `size() * sizeof(element)`. When the range is empty, the returned
    buffer has `data() == nullptr` and `size() == 0`.

    A temporary container's storage ends with the full-expression; keep
    a buffer made from one only within that expression. A temporary
    view such as `std::span` is safe when its underlying storage
    outlives the buffer.

    @param data The range whose storage is referenced. It must
        outlive the returned buffer.

    @return A buffer referring to the range's storage.
*/
template<detail::mutable_contiguous_range T>
[[nodiscard]] constexpr
mutable_buffer
make_buffer(T&& data) noexcept
{
    return mutable_buffer(
        std::ranges::size(data) ? std::ranges::data(data) : nullptr,
        std::ranges::size(data) * sizeof(std::ranges::range_value_t<T>));
}
#else
template<class T,
    std::enable_if_t<
        detail::contiguous_range_traits<T>::ok &&
        !detail::contiguous_range_traits<T>::is_const, int> = 0>
[[nodiscard]] constexpr
mutable_buffer
make_buffer(T&& data) noexcept
{
    return mutable_buffer(
        std::size(data) ? std::data(data) : nullptr,
        std::size(data) * sizeof(
            typename detail::contiguous_range_traits<T>::value_type));
}
#endif

#if BOOST_CAPY_HAS_CONCEPTS
/** Return a buffer from a mutable contiguous range, clamped to a maximum size.

    Like the unclamped overload, but the result is no larger than
    `max_size` bytes. Its size is the smaller of
    `size() * sizeof(element)` and `max_size`.

    @param data The range whose storage is referenced. It must
        outlive the returned buffer.
    @param max_size The maximum size, in bytes, of the result.
    @return A buffer referring to the range's storage.
*/
template<detail::mutable_contiguous_range T>
[[nodiscard]] constexpr
mutable_buffer
make_buffer(
    T&& data,
    std::size_t max_size) noexcept
{
    auto const n = std::ranges::size(data) * sizeof(std::ranges::range_value_t<T>);
    return mutable_buffer(
        std::ranges::size(data) ? std::ranges::data(data) : nullptr,
        n < max_size ? n : max_size);
}
#else
template<class T,
    std::enable_if_t<
        detail::contiguous_range_traits<T>::ok &&
        !detail::contiguous_range_traits<T>::is_const, int> = 0>
[[nodiscard]] constexpr
mutable_buffer
make_buffer(
    T&& data,
    std::size_t max_size) noexcept
{
    auto const n = std::size(data) * sizeof(
        typename detail::contiguous_range_traits<T>::value_type);
    return mutable_buffer(
        std::size(data) ? std::data(data) : nullptr,
        n < max_size ? n : max_size);
}
#endif

#if BOOST_CAPY_HAS_CONCEPTS
/** Return a buffer from a const contiguous range.

    Accepts any sized, contiguous range of trivially copyable,
    non-volatile elements with const access, including const
    `std::vector`, `std::array`, `std::string`, `std::span`,
    `boost::span`, and string literals. The returned buffer refers to
    the range's storage, which must outlive the buffer. Its size, in
    bytes, is `size() * sizeof(element)`. When the range is empty, the
    returned buffer has `data() == nullptr` and `size() == 0`.

    For a string literal the buffer includes the terminating null
    character. Use `std::string_view` to exclude it.

    @param data The range whose storage is referenced. It must
        outlive the returned buffer.

    @return A buffer referring to the range's storage.
*/
template<detail::const_contiguous_range T>
[[nodiscard]] constexpr
const_buffer
make_buffer(T&& data) noexcept
{
    return const_buffer(
        std::ranges::size(data) ? std::ranges::data(data) : nullptr,
        std::ranges::size(data) * sizeof(std::ranges::range_value_t<T>));
}
#else
template<class T,
    std::enable_if_t<
        detail::contiguous_range_traits<T>::ok &&
        detail::contiguous_range_traits<T>::is_const, int> = 0>
[[nodiscard]] constexpr
const_buffer
make_buffer(T&& data) noexcept
{
    return const_buffer(
        std::size(data) ? std::data(data) : nullptr,
        std::size(data) * sizeof(
            typename detail::contiguous_range_traits<T>::value_type));
}
#endif

#if BOOST_CAPY_HAS_CONCEPTS
/** Return a buffer from a const contiguous range, clamped to a maximum size.

    Like the unclamped overload, but the result is no larger than
    `max_size` bytes. Its size is the smaller of
    `size() * sizeof(element)` and `max_size`.

    @param data The range whose storage is referenced. It must
        outlive the returned buffer.
    @param max_size The maximum size, in bytes, of the result.
    @return A buffer referring to the range's storage.
*/
template<detail::const_contiguous_range T>
[[nodiscard]] constexpr
const_buffer
make_buffer(
    T&& data,
    std::size_t max_size) noexcept
{
    auto const n = std::ranges::size(data) * sizeof(std::ranges::range_value_t<T>);
    return const_buffer(
        std::ranges::size(data) ? std::ranges::data(data) : nullptr,
        n < max_size ? n : max_size);
}
#else
template<class T,
    std::enable_if_t<
        detail::contiguous_range_traits<T>::ok &&
        detail::contiguous_range_traits<T>::is_const, int> = 0>
[[nodiscard]] constexpr
const_buffer
make_buffer(
    T&& data,
    std::size_t max_size) noexcept
{
    auto const n = std::size(data) * sizeof(
        typename detail::contiguous_range_traits<T>::value_type);
    return const_buffer(
        std::size(data) ? std::data(data) : nullptr,
        n < max_size ? n : max_size);
}
#endif

} // capy
} // boost

BOOST_CAPY_MSVC_WARNING_POP

#endif
