//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_BUFFERS_ASIO_HPP
#define BOOST_CAPY_BUFFERS_ASIO_HPP

#include <boost/capy/detail/config.hpp>
#include <boost/capy/buffers.hpp>
#include <boost/asio/buffer.hpp>

#include <compare>
#include <concepts>
#include <cstddef>
#include <iterator>
#include <type_traits>
#include <utility>

namespace boost {
namespace capy {

namespace detail {

// true when BS itself or its range element is convertible
// to asio::const_buffer (i.e. it is an asio-native sequence)
template<class BS, class = void>
constexpr bool is_native_asio_v = false;

template<class BS>
constexpr bool is_native_asio_v<BS,
    std::enable_if_t<
        std::is_convertible_v<BS const&, asio::const_buffer> ||
        std::is_convertible_v<BS const&, asio::mutable_buffer>>> = true;

template<class BS>
constexpr bool is_native_asio_v<BS,
    std::enable_if_t<
        !std::is_convertible_v<BS const&, asio::const_buffer> &&
        !std::is_convertible_v<BS const&, asio::mutable_buffer> &&
        std::ranges::bidirectional_range<BS const> &&
        std::ranges::common_range<BS const> && (
            std::is_convertible_v<
                std::ranges::range_reference_t<BS const>,
                asio::const_buffer> ||
            std::is_convertible_v<
                std::ranges::range_reference_t<BS const>,
                asio::mutable_buffer>)>> = true;

/** Adapts a buffer sequence so its iterators yield the other library's buffer type.

    When the source is an asio-native sequence the adaptor's
    iterators produce `capy::mutable_buffer` or `capy::const_buffer`.
    Otherwise the source is a capy sequence and the iterators
    produce `asio::mutable_buffer` or `asio::const_buffer`.

    @tparam BufferSequence The source buffer sequence type.
    @tparam IsMutable Whether the target buffer type is mutable.
    @tparam NativeAsio Whether the source sequence uses Asio buffer types.
*/
template<
    class BufferSequence,
    bool IsMutable,
    bool NativeAsio>
class buffer_sequence_adaptor
{
    static constexpr bool native_asio = NativeAsio;
    static constexpr bool is_single_asio =
        native_asio && (
            std::is_convertible_v<BufferSequence const&, asio::const_buffer> ||
            std::is_convertible_v<BufferSequence const&, asio::mutable_buffer>);

    static auto get_begin(BufferSequence const& bs) noexcept
    {
        if constexpr (is_single_asio)
            return std::addressof(bs);
        else if constexpr (native_asio)
            return asio::buffer_sequence_begin(bs);
        else
            return capy::buffer_sequence_begin(bs);
    }

    static auto get_end(BufferSequence const& bs) noexcept
    {
        if constexpr (is_single_asio)
            return std::addressof(bs) + 1;
        else if constexpr (native_asio)
            return asio::buffer_sequence_end(bs);
        else
            return capy::buffer_sequence_end(bs);
    }

    using source_iterator = decltype(
        get_begin(std::declval<BufferSequence const&>()));

    using source_value_type = std::conditional_t<
        native_asio,
        std::conditional_t<IsMutable, asio::mutable_buffer, asio::const_buffer>,
        std::conditional_t<IsMutable, capy::mutable_buffer, capy::const_buffer>>;

public:
    using value_type = std::conditional_t<
        native_asio,
        std::conditional_t<IsMutable, capy::mutable_buffer, capy::const_buffer>,
        std::conditional_t<IsMutable, asio::mutable_buffer, asio::const_buffer>>;

    class const_iterator
    {
        source_iterator it_{};

    public:
        using value_type = buffer_sequence_adaptor::value_type;
        struct arrow_proxy
        {
            value_type v_;
            value_type const* operator->() const noexcept { return &v_; }
        };
        using reference = value_type;
        using pointer = arrow_proxy;
        using difference_type = std::ptrdiff_t;

        using iterator_concept = std::conditional_t<
            std::random_access_iterator<source_iterator>,
            std::random_access_iterator_tag,
            std::bidirectional_iterator_tag>;
        using iterator_category = iterator_concept;

        const_iterator() = default;

        explicit const_iterator(
            source_iterator it) noexcept
            : it_(it)
        {
        }

        reference operator*() const noexcept
        {
            source_value_type b(*it_);
            return value_type(b.data(), b.size());
        }

        arrow_proxy operator->() const noexcept
        {
            return arrow_proxy{**this};
        }

        const_iterator&
        operator++() noexcept
        {
            ++it_;
            return *this;
        }

        const_iterator
        operator++(int) noexcept
        {
            auto tmp = *this;
            ++*this;
            return tmp;
        }

        const_iterator&
        operator--() noexcept
        {
            --it_;
            return *this;
        }

        const_iterator
        operator--(int) noexcept
        {
            auto tmp = *this;
            --*this;
            return tmp;
        }

        bool operator==(
            const_iterator const& other) const noexcept
        {
            return it_ == other.it_;
        }

        bool operator!=(
            const_iterator const& other) const noexcept
        {
            return it_ != other.it_;
        }

        // Random access, when the source supports it

        const_iterator&
        operator+=(difference_type n) noexcept
            requires std::random_access_iterator<source_iterator>
        {
            it_ += n;
            return *this;
        }

        const_iterator&
        operator-=(difference_type n) noexcept
            requires std::random_access_iterator<source_iterator>
        {
            it_ -= n;
            return *this;
        }

        reference
        operator[](difference_type n) const noexcept
            requires std::random_access_iterator<source_iterator>
        {
            return *(*this + n);
        }

        friend const_iterator
        operator+(
            const_iterator it,
            difference_type n) noexcept
            requires std::random_access_iterator<source_iterator>
        {
            it += n;
            return it;
        }

        friend const_iterator
        operator+(
            difference_type n,
            const_iterator it) noexcept
            requires std::random_access_iterator<source_iterator>
        {
            it += n;
            return it;
        }

        friend const_iterator
        operator-(
            const_iterator it,
            difference_type n) noexcept
            requires std::random_access_iterator<source_iterator>
        {
            it -= n;
            return it;
        }

        friend difference_type
        operator-(
            const_iterator const& a,
            const_iterator const& b) noexcept
            requires std::random_access_iterator<source_iterator>
        {
            return a.it_ - b.it_;
        }

        auto operator<=>(
            const_iterator const& other) const noexcept
            requires std::random_access_iterator<source_iterator>
        {
            if constexpr (std::three_way_comparable<source_iterator>)
            {
                return it_ <=> other.it_;
            }
            else
            {
                if(it_ < other.it_)
                    return std::strong_ordering::less;
                if(other.it_ < it_)
                    return std::strong_ordering::greater;
                return std::strong_ordering::equal;
            }
        }
    };

    template<class BS>
        requires (!std::same_as<
            std::remove_cvref_t<BS>, buffer_sequence_adaptor>) &&
            std::constructible_from<BufferSequence, BS>
    explicit buffer_sequence_adaptor(BS&& bs)
        noexcept(std::is_nothrow_constructible_v<
            BufferSequence, BS&&>)
        : bs_(std::forward<BS>(bs))
    {
    }

    const_iterator
    begin() const noexcept
    {
        return const_iterator(get_begin(bs_));
    }

    const_iterator
    end() const noexcept
    {
        return const_iterator(get_end(bs_));
    }

private:
    BufferSequence bs_;
};

} // detail

/** Adapt a capy buffer sequence for use with Asio.

    Returns a wrapper whose iterators dereference to
    `asio::mutable_buffer` or `asio::const_buffer`,
    depending on whether the source satisfies
    @ref MutableBufferSequence. Range sequences must be
    const-iterable bidirectional common ranges.

    The result stores its own copy of `bs` (moved when `bs` is an
    rvalue). It does not own the underlying memory: any memory
    regions and any buffer array referenced by a view such as
    `std::span` must outlive the returned adaptor.

    @throws Any exception thrown by copying or moving `bs`.

    @param bs The capy buffer sequence to adapt.
    @return An adapted buffer sequence usable with Asio.

    @see @ref from_asio, @ref ConstBufferSequence, @ref MutableBufferSequence
*/
template<class BS>
    requires ConstBufferSequence<std::remove_cvref_t<BS>> &&
        std::constructible_from<std::remove_cvref_t<BS>, BS> &&
        (ConstBuffer<std::remove_cvref_t<BS>> || (
            std::ranges::bidirectional_range<std::remove_cvref_t<BS> const> &&
            std::ranges::common_range<std::remove_cvref_t<BS> const>))
auto
to_asio(BS&& bs)
{
    using Seq = std::remove_cvref_t<BS>;
    constexpr bool is_mutable =
        MutableBufferSequence<Seq>;

    return detail::buffer_sequence_adaptor<
        Seq, is_mutable, false>(
            std::forward<BS>(bs));
}

/** Adapt an Asio buffer sequence for use with capy.

    Returns a wrapper whose iterators dereference to
    `capy::mutable_buffer` or `capy::const_buffer`. For a single
    buffer, mutability is determined by convertibility to
    `asio::mutable_buffer`; for a range, by convertibility of
    its const range reference type to `asio::mutable_buffer`.
    Accepts copy-constructible single Asio buffers and
    copy-constructible, const-iterable bidirectional common ranges
    of Asio buffers.

    The result stores its own copy of `bs` (moved when `bs` is an
    rvalue). It does not own the underlying memory: any memory
    regions and any buffer array referenced by a view such as
    `std::span` must outlive the returned adaptor.

    @throws Any exception thrown by copying or moving `bs`.

    @param bs The Asio buffer sequence to adapt.
    @return An adapted buffer sequence usable with capy.

    @see @ref to_asio, @ref ConstBufferSequence, @ref MutableBufferSequence
*/
template<class BS>
    requires detail::is_native_asio_v<std::remove_cvref_t<BS>> &&
        std::copy_constructible<std::remove_cvref_t<BS>> &&
        std::constructible_from<std::remove_cvref_t<BS>, BS>
auto
from_asio(BS&& bs)
{
    using Seq = std::remove_cvref_t<BS>;

    constexpr bool is_mutable = [] {
        if constexpr (std::is_convertible_v<Seq const&, asio::mutable_buffer>)
            return true;
        else if constexpr (std::is_convertible_v<Seq const&, asio::const_buffer>)
            return false;
        else
            return std::is_convertible_v<
                std::ranges::range_reference_t<Seq const>,
                asio::mutable_buffer>;
    }();

    return detail::buffer_sequence_adaptor<
        Seq, is_mutable, true>(
            std::forward<BS>(bs));
}

} // capy
} // boost

#endif
