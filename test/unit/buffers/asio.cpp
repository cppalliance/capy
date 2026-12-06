//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#if BOOST_CAPY_HAS_ASIO

#include <boost/capy/buffers.hpp>
#include <boost/capy/buffers/asio.hpp>
#include <boost/capy/detail/buffer_array.hpp>
#include <boost/capy/buffers/buffer_copy.hpp>
#include <boost/asio/buffer.hpp>

#include <array>
#include <list>
#include <ranges>
#include <span>
#include <type_traits>
#include <vector>

#include "test_buffers.hpp"

namespace boost {
namespace capy {

//------------------------------------------------
// to_asio result satisfies asio buffer sequence traits

using to_asio_const_t = decltype(
    to_asio(std::declval<detail::const_buffer_array<4> const&>()));
using to_asio_mutable_t = decltype(
    to_asio(std::declval<detail::mutable_buffer_array<4> const&>()));

static_assert(asio::is_const_buffer_sequence<to_asio_const_t>::value);
static_assert(asio::is_const_buffer_sequence<to_asio_mutable_t>::value);
static_assert(!asio::is_mutable_buffer_sequence<to_asio_const_t>::value);
static_assert(asio::is_mutable_buffer_sequence<to_asio_mutable_t>::value);

//------------------------------------------------
// from_asio result satisfies capy buffer sequence concepts

using from_asio_const_t = decltype(
    from_asio(std::declval<std::span<asio::const_buffer const>>()));
using from_asio_mutable_t = decltype(
    from_asio(std::declval<std::span<asio::mutable_buffer const>>()));

static_assert(ConstBufferSequence<from_asio_const_t>);
static_assert(ConstBufferSequence<from_asio_mutable_t>);
static_assert(!MutableBufferSequence<from_asio_const_t>);
static_assert(MutableBufferSequence<from_asio_mutable_t>);

//------------------------------------------------
// to_asio iterator dereferences to asio buffer types

static_assert(std::is_same_v<
    to_asio_const_t::const_iterator::value_type,
    asio::const_buffer>);
static_assert(std::is_same_v<
    to_asio_mutable_t::const_iterator::value_type,
    asio::mutable_buffer>);

//------------------------------------------------
// from_asio iterator dereferences to capy buffer types

static_assert(std::is_same_v<
    from_asio_const_t::const_iterator::value_type,
    capy::const_buffer>);
static_assert(std::is_same_v<
    from_asio_mutable_t::const_iterator::value_type,
    capy::mutable_buffer>);

//------------------------------------------------

struct ra_no_spaceship_iter
{
    using iterator_category = std::random_access_iterator_tag;
    using value_type = const_buffer;
    using difference_type = std::ptrdiff_t;
    using pointer = const_buffer const*;
    using reference = const_buffer const&;

    const_buffer const* p = nullptr;

    reference operator*() const noexcept { return *p; }
    reference operator[](difference_type n) const noexcept { return p[n]; }
    ra_no_spaceship_iter& operator++() noexcept { ++p; return *this; }
    ra_no_spaceship_iter operator++(int) noexcept { auto t = *this; ++p; return t; }
    ra_no_spaceship_iter& operator--() noexcept { --p; return *this; }
    ra_no_spaceship_iter operator--(int) noexcept { auto t = *this; --p; return t; }
    ra_no_spaceship_iter& operator+=(difference_type n) noexcept { p += n; return *this; }
    ra_no_spaceship_iter& operator-=(difference_type n) noexcept { p -= n; return *this; }
    friend ra_no_spaceship_iter operator+(ra_no_spaceship_iter it, difference_type n) noexcept { return {it.p + n}; }
    friend ra_no_spaceship_iter operator+(difference_type n, ra_no_spaceship_iter it) noexcept { return {it.p + n}; }
    friend ra_no_spaceship_iter operator-(ra_no_spaceship_iter it, difference_type n) noexcept { return {it.p - n}; }
    friend difference_type operator-(ra_no_spaceship_iter a, ra_no_spaceship_iter b) noexcept { return a.p - b.p; }
    bool operator==(ra_no_spaceship_iter const& o) const noexcept { return p == o.p; }
    bool operator!=(ra_no_spaceship_iter const& o) const noexcept { return p != o.p; }
    bool operator<(ra_no_spaceship_iter const& o) const noexcept { return p < o.p; }
    bool operator<=(ra_no_spaceship_iter const& o) const noexcept { return p <= o.p; }
    bool operator>(ra_no_spaceship_iter const& o) const noexcept { return p > o.p; }
    bool operator>=(ra_no_spaceship_iter const& o) const noexcept { return p >= o.p; }
};

struct ra_no_spaceship_range
{
    const_buffer bufs[2];
    ra_no_spaceship_iter begin() const noexcept { return {bufs}; }
    ra_no_spaceship_iter end() const noexcept { return {bufs + 2}; }
};

struct asio_test
{
    void
    test_to_asio_const()
    {
        char const data[] = "Hello";
        const_buffer cb(data, 5);

        auto adapted = to_asio(cb);
        auto it = adapted.begin();
        auto end = adapted.end();
        BOOST_TEST(it != end);

        asio::const_buffer ab = *it;
        BOOST_TEST_EQ(ab.data(), cb.data());
        BOOST_TEST_EQ(ab.size(), cb.size());

        ++it;
        BOOST_TEST(it == end);
    }

    void
    test_to_asio_mutable()
    {
        char data[] = "Hello";
        mutable_buffer mb(data, 5);

        auto adapted = to_asio(mb);
        auto it = adapted.begin();
        auto end = adapted.end();
        BOOST_TEST(it != end);

        asio::mutable_buffer ab = *it;
        BOOST_TEST_EQ(ab.data(), mb.data());
        BOOST_TEST_EQ(ab.size(), mb.size());

        ++it;
        BOOST_TEST(it == end);
    }

    void
    test_to_asio_array()
    {
        char d1[] = "abc";
        char d2[] = "defgh";
        detail::mutable_buffer_array<4> bufs;
        bufs = detail::mutable_buffer_array<4>(
            std::array<mutable_buffer, 2>{{
                mutable_buffer(d1, 3),
                mutable_buffer(d2, 5)
            }});

        auto adapted = to_asio(bufs);
        auto it = adapted.begin();
        auto end = adapted.end();

        asio::mutable_buffer ab0 = *it;
        BOOST_TEST_EQ(ab0.data(), static_cast<void*>(d1));
        BOOST_TEST_EQ(ab0.size(), 3u);
        ++it;

        asio::mutable_buffer ab1 = *it;
        BOOST_TEST_EQ(ab1.data(), static_cast<void*>(d2));
        BOOST_TEST_EQ(ab1.size(), 5u);
        ++it;

        BOOST_TEST(it == end);
    }

    void
    test_from_asio_const()
    {
        char const data[] = "Hello";
        asio::const_buffer ab(data, 5);
        std::span<asio::const_buffer const> sp(&ab, 1);

        auto adapted = from_asio(sp);
        auto it = adapted.begin();
        auto end = adapted.end();
        BOOST_TEST(it != end);

        const_buffer cb = *it;
        BOOST_TEST_EQ(cb.data(), ab.data());
        BOOST_TEST_EQ(cb.size(), ab.size());

        ++it;
        BOOST_TEST(it == end);
    }

    void
    test_from_asio_mutable()
    {
        char data[] = "Hello";
        asio::mutable_buffer ab(data, 5);
        std::span<asio::mutable_buffer const> sp(&ab, 1);

        auto adapted = from_asio(sp);
        auto it = adapted.begin();
        auto end = adapted.end();
        BOOST_TEST(it != end);

        mutable_buffer mb = *it;
        BOOST_TEST_EQ(mb.data(), ab.data());
        BOOST_TEST_EQ(mb.size(), ab.size());

        ++it;
        BOOST_TEST(it == end);
    }

    void
    test_from_asio_array()
    {
        char d1[] = "abc";
        char d2[] = "defgh";
        std::array<asio::mutable_buffer, 2> asio_bufs{{
            asio::mutable_buffer(d1, 3),
            asio::mutable_buffer(d2, 5)
        }};

        auto adapted = from_asio(asio_bufs);
        auto it = adapted.begin();
        auto end = adapted.end();

        mutable_buffer mb0 = *it;
        BOOST_TEST_EQ(mb0.data(), static_cast<void*>(d1));
        BOOST_TEST_EQ(mb0.size(), 3u);
        ++it;

        mutable_buffer mb1 = *it;
        BOOST_TEST_EQ(mb1.data(), static_cast<void*>(d2));
        BOOST_TEST_EQ(mb1.size(), 5u);
        ++it;

        BOOST_TEST(it == end);
    }

    void
    test_roundtrip()
    {
        // capy -> asio -> capy preserves data/size
        char data[] = "roundtrip";
        mutable_buffer mb(data, 9);

        auto asio_adapted = to_asio(mb);
        auto it = asio_adapted.begin();
        asio::mutable_buffer ab = *it;

        std::span<asio::mutable_buffer const> sp(&ab, 1);
        auto capy_adapted = from_asio(sp);
        auto it2 = capy_adapted.begin();
        mutable_buffer mb2 = *it2;

        BOOST_TEST_EQ(mb2.data(), mb.data());
        BOOST_TEST_EQ(mb2.size(), mb.size());
    }

    void
    test_bidirectional()
    {
        char d1[] = "ab";
        char d2[] = "cd";
        std::array<asio::const_buffer, 2> asio_bufs{{
            asio::const_buffer(d1, 2),
            asio::const_buffer(d2, 2)
        }};

        auto adapted = from_asio(asio_bufs);
        auto it = adapted.end();
        auto beg = adapted.begin();

        --it;
        const_buffer cb1 = *it;
        BOOST_TEST_EQ(cb1.data(), static_cast<void const*>(d2));

        --it;
        const_buffer cb0 = *it;
        BOOST_TEST_EQ(cb0.data(), static_cast<void const*>(d1));

        BOOST_TEST(it == beg);
    }

    void
    test_random_access()
    {
        char d1[] = "ab";
        char d2[] = "cd";
        char d3[] = "ef";
        std::array<asio::const_buffer, 3> asio_bufs{{
            asio::const_buffer(d1, 2),
            asio::const_buffer(d2, 2),
            asio::const_buffer(d3, 2)
        }};

        auto adapted = from_asio(asio_bufs);
        auto beg = adapted.begin();
        auto end = adapted.end();

        BOOST_TEST_EQ(end - beg, 3);
        BOOST_TEST(beg < end);

        auto mid = beg + 1;
        const_buffer cb = *mid;
        BOOST_TEST_EQ(cb.data(), static_cast<void const*>(d2));

        cb = beg[2];
        BOOST_TEST_EQ(cb.data(), static_cast<void const*>(d3));

        mid += 1;
        cb = *mid;
        BOOST_TEST_EQ(cb.data(), static_cast<void const*>(d3));

        mid -= 2;
        cb = *mid;
        BOOST_TEST_EQ(cb.data(), static_cast<void const*>(d1));
    }

    void
    test_move_semantics()
    {
        char d1[] = "abc";
        detail::mutable_buffer_array<4> bufs;
        bufs = detail::mutable_buffer_array<4>(
            mutable_buffer(d1, 3));

        auto adapted = to_asio(std::move(bufs));
        auto it = adapted.begin();
        asio::mutable_buffer ab = *it;
        BOOST_TEST_EQ(ab.data(), static_cast<void*>(d1));
        BOOST_TEST_EQ(ab.size(), 3u);
    }

    void
    test_copy_construct_non_const()
    {
        char buf[4]{};
        auto adapted = to_asio(mutable_buffer(buf, 4));
        using T = decltype(adapted);
        T copy(adapted);
        BOOST_TEST_EQ((*copy.begin()).data(), static_cast<void*>(buf));
        BOOST_TEST_EQ((*copy.begin()).size(), 4u);
        static_assert(!std::is_constructible_v<T, int>);
    }

    void
    test_random_access_without_spaceship()
    {
        static_assert(std::random_access_iterator<ra_no_spaceship_iter>);
        static_assert(!std::three_way_comparable<ra_no_spaceship_iter>);

        char d1[] = "ab";
        char d2[] = "cd";
        ra_no_spaceship_range rng{{const_buffer(d1, 2), const_buffer(d2, 2)}};
        auto adapted = to_asio(rng);
        using it_t = decltype(adapted.begin());
        static_assert(std::random_access_iterator<it_t>);

        auto b = adapted.begin();
        auto e = adapted.end();
        BOOST_TEST(b < e);
        BOOST_TEST(e > b);
        BOOST_TEST(b <= b);
        BOOST_TEST(e >= b);
    }

    void
    test_from_asio_constraints_and_dual_buf()
    {
        constexpr auto can_from_asio = []<class T>() {
            return requires(T x) { from_asio(x); };
        };
        static_assert(!can_from_asio.template operator()<std::vector<int> const&>());

        struct dual_buf
        {
            char const* p;
            std::size_t n;
            operator const_buffer() const noexcept { return {p, n}; }
            operator asio::const_buffer() const noexcept { return {p, n}; }
        };

        auto adapted_to = to_asio(dual_buf{"hi", 2});
        static_assert(std::same_as<
            typename decltype(adapted_to)::value_type,
            asio::const_buffer>);
        BOOST_TEST_EQ((*adapted_to.begin()).size(), 2u);

        auto adapted_from = from_asio(dual_buf{"hi", 2});
        static_assert(std::same_as<
            typename decltype(adapted_from)::value_type,
            const_buffer>);
        BOOST_TEST_EQ((*adapted_from.begin()).size(), 2u);
    }

    void
    test_non_common_and_non_const_iterable_rejected()
    {
        constexpr auto can_to_asio = []<class T>() {
            return requires(T x) { to_asio(x); };
        };
        constexpr auto can_from_asio = []<class T>() {
            return requires(T x) { from_asio(x); };
        };

        using non_common_capy = decltype(
            std::views::take(std::declval<std::list<const_buffer>&>(), 1));
        using non_common_asio = decltype(
            std::views::take(std::declval<std::list<asio::const_buffer>&>(), 1));

        static_assert(!can_to_asio.template operator()<non_common_capy&>());
        static_assert(!can_from_asio.template operator()<non_common_asio&>());

        struct mut_only_capy_seq
        {
            const_buffer* p;
            const_buffer* begin() noexcept { return p; }
            const_buffer* end() noexcept { return p; }
        };
        struct mut_only_asio_seq
        {
            asio::const_buffer* p;
            asio::const_buffer* begin() noexcept { return p; }
            asio::const_buffer* end() noexcept { return p; }
        };

        static_assert(!can_to_asio.template operator()<mut_only_capy_seq&>());
        static_assert(!can_from_asio.template operator()<mut_only_asio_seq&>());

        // Non-const conversion operator must be rejected by from_asio
        struct non_const_asio_conv
        {
            operator asio::const_buffer() noexcept { return {}; }
        };
        static_assert(!can_from_asio.template operator()<non_const_asio_conv&>());

        // Type convertible only to asio::mutable_buffer (not directly to
        // asio::const_buffer without two user-defined conversions)
        struct asio_mut_only
        {
            char* p;
            std::size_t n;
            operator asio::mutable_buffer() const noexcept { return {p, n}; }
        };
        static_assert(can_from_asio.template operator()<asio_mut_only&>());
        char data[4] = "xyz";
        auto adapted = from_asio(asio_mut_only{data, 3});
        static_assert(std::same_as<
            typename decltype(adapted)::value_type, mutable_buffer>);
        BOOST_TEST_EQ(adapted.begin()->size(), 3u);
        BOOST_TEST_EQ(adapted.begin()->data(), data);
    }

    void
    run()
    {
        test_to_asio_const();
        test_to_asio_mutable();
        test_to_asio_array();
        test_from_asio_const();
        test_from_asio_mutable();
        test_from_asio_array();
        test_roundtrip();
        test_bidirectional();
        test_random_access();
        test_move_semantics();
        test_copy_construct_non_const();
        test_random_access_without_spaceship();
        test_from_asio_constraints_and_dual_buf();
        test_non_common_and_non_const_iterable_rejected();
    }
};

TEST_SUITE(
    asio_test,
    "boost.capy.buffers.asio");

} // capy
} // boost

#endif // BOOST_CAPY_HAS_ASIO
