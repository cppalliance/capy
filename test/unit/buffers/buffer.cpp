//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Steve Gerbino
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/buffers.hpp>

#include <boost/capy.hpp>
#include <boost/capy/detail/consuming_buffers.hpp>
#include <array>
#include <list>
#include <ranges>
#include <span>
#include <type_traits>
#include <vector>

#include "test_buffers.hpp"

namespace boost {
namespace capy {

// Named types give the function objects one identity across translation
// units, which an inline function in a module interface can expose.
static_assert(std::is_same_v<
    decltype(buffer_sequence_begin), buffer_sequence_begin_fn const>);
static_assert(std::is_same_v<
    decltype(buffer_sequence_end), buffer_sequence_end_fn const>);
static_assert(std::is_same_v<
    decltype(buffer_size), buffer_size_fn const>);
static_assert(std::is_same_v<
    decltype(buffers_empty), buffers_empty_fn const>);

// Buffer Sequence Concepts

static_assert(  ConstBufferSequence<const_buffer>);
static_assert(  ConstBufferSequence<mutable_buffer>);
static_assert(! MutableBufferSequence<const_buffer>);
static_assert(  MutableBufferSequence<mutable_buffer>);

static_assert(  ConstBufferSequence<const_buffer const>);
static_assert(  ConstBufferSequence<mutable_buffer const>);
static_assert(! MutableBufferSequence<const_buffer const>);
static_assert(  MutableBufferSequence<mutable_buffer const>);

static_assert(  ConstBufferSequence<std::span<const_buffer>>);
static_assert(  ConstBufferSequence<std::span<mutable_buffer>>);
static_assert(! MutableBufferSequence<std::span<const_buffer>>);
static_assert(  MutableBufferSequence<std::span<mutable_buffer>>);

static_assert(  ConstBufferSequence<std::span<const_buffer const>>);
static_assert(  ConstBufferSequence<std::span<mutable_buffer const>>);
static_assert(! MutableBufferSequence<std::span<const_buffer const>>);
static_assert(  MutableBufferSequence<std::span<mutable_buffer const>>);

static_assert(  ConstBufferSequence<std::array<const_buffer const, 3>>);
static_assert(  ConstBufferSequence<std::array<mutable_buffer const, 3>>);
static_assert(! MutableBufferSequence<std::array<const_buffer const, 3>>);
static_assert(  MutableBufferSequence<std::array<mutable_buffer const, 3>>);

static_assert(! ConstBufferSequence<const_buffer[3]>);
static_assert(! ConstBufferSequence<mutable_buffer[3]>);
static_assert(! MutableBufferSequence<const_buffer[3]>);
static_assert(! MutableBufferSequence<mutable_buffer[3]>);

// User types with conversion operators

namespace {

struct converts_to_const
{
    operator const_buffer() const noexcept { return {}; }
};

// Reaching const_buffer would take two user-defined conversions
struct converts_to_mutable_only
{
    operator mutable_buffer() const noexcept { return {}; }
};

struct converts_to_both
{
    operator mutable_buffer() const noexcept { return {}; }
    operator const_buffer() const noexcept { return {}; }
};

// A single buffer that is also a range of mutable buffers
struct converts_to_const_range_of_mutable
    : std::vector<mutable_buffer>
{
    const_buffer whole;

    operator const_buffer() const noexcept { return whole; }
};

// GCC and Clang find const_buffer(x) ambiguous, so this is only a range
// of const_buffer. MSVC resolves it, so there it is one mutable buffer.
struct ambiguous_range_of_const
    : std::vector<const_buffer>
{
    mutable_buffer whole;
    const_buffer whole_const;

    operator const_buffer const&() const noexcept { return whole_const; }
    operator mutable_buffer() const noexcept { return whole; }
};

// The library converts elements through a const reference
struct converts_non_const
{
    operator mutable_buffer() noexcept { return {}; }
    operator const_buffer() noexcept { return {}; }
};

// The library iterates buffer sequences through a const reference
struct non_const_seq
{
    const_buffer bufs[2];
    const_buffer* begin() noexcept { return bufs; }
    const_buffer* end() noexcept { return bufs + 2; }
};

struct non_const_mut_seq
{
    mutable_buffer bufs[2];
    mutable_buffer* begin() noexcept { return bufs; }
    mutable_buffer* end() noexcept { return bufs + 2; }
};

struct user_buffer
{
    char* p;
    std::size_t n;

    operator mutable_buffer() const noexcept { return { p, n }; }
    operator const_buffer() const noexcept { return { p, n }; }

    
    // The following is to have API without default constructors or copy/move assignments.
    // this is to make sure that constrained templates use only the API advertised
    // by the concepts.

    struct init_t {};  
    user_buffer(init_t, char* p_, std::size_t n_) : p{p_}, n{n_} {}
    user_buffer(user_buffer&&) = default;
    user_buffer(user_buffer const&) = default;
    user_buffer& operator=(user_buffer&&) = delete;
    user_buffer& operator=(user_buffer const&) = delete;
};

// Not a sequence itself, but adapts any of them, the way a type-erasing
// parameter does. Copying it deduces the converting constructor with
// BS = adapts_seq, whose constraint must then fail on the shape of the
// type, before it gets to copy_constructible<adapts_seq>, which is the
// question being decided.
struct adapts_seq
{
    void const* p = nullptr;

    adapts_seq() = default;

    template<ConstBufferSequence BS>
    adapts_seq(BS const& bs) noexcept : p(&bs) {}
};

struct adapts_mut_seq
{
    void const* p = nullptr;

    adapts_mut_seq() = default;

    template<MutableBufferSequence BS>
    adapts_mut_seq(BS const& bs) noexcept : p(&bs) {}
};

} // namespace

static_assert(  ConstBuffer<const_buffer>);
static_assert(  ConstBuffer<mutable_buffer>);
static_assert(! MutableBuffer<const_buffer>);
static_assert(  MutableBuffer<mutable_buffer>);

static_assert(  ConstBuffer<converts_to_const>);
static_assert(! MutableBuffer<converts_to_const>);
static_assert(! ConstBuffer<converts_to_mutable_only>);
static_assert(! MutableBuffer<converts_to_mutable_only>);
static_assert(  ConstBuffer<converts_to_both>);
static_assert(  MutableBuffer<converts_to_both>);

static_assert(  ConstBufferSequence<converts_to_const>);
static_assert(! MutableBufferSequence<converts_to_const>);
static_assert(! ConstBufferSequence<converts_to_mutable_only>);
static_assert(! MutableBufferSequence<converts_to_mutable_only>);
static_assert(! MutableBufferSequence<std::array<converts_to_mutable_only, 2>>);
static_assert(! ConstBufferSequence<converts_non_const>);
static_assert(! MutableBufferSequence<converts_non_const>);
static_assert(! ConstBufferSequence<non_const_seq>);
static_assert(! MutableBufferSequence<non_const_seq>);
static_assert(! ConstBufferSequence<non_const_mut_seq>);
static_assert(! MutableBufferSequence<non_const_mut_seq>);
static_assert(! std::invocable<decltype(buffer_sequence_begin), non_const_seq const&>);
static_assert(! std::invocable<decltype(buffer_sequence_end), non_const_seq const&>);
static_assert(  std::copy_constructible<adapts_seq>);
static_assert(! ConstBufferSequence<adapts_seq>);
static_assert(  std::copy_constructible<adapts_mut_seq>);
static_assert(! MutableBufferSequence<adapts_mut_seq>);
static_assert(  ConstBufferSequence<converts_to_both>);
static_assert(  MutableBufferSequence<converts_to_both>);
static_assert(  MutableBufferSequence<std::array<converts_to_both, 2>>);

static_assert(  ConstBuffer<converts_to_const_range_of_mutable>);
static_assert(  ConstBufferSequence<converts_to_const_range_of_mutable>);
static_assert(! MutableBufferSequence<converts_to_const_range_of_mutable>);
static_assert(  ConstBufferSequence<ambiguous_range_of_const>);
static_assert(
    MutableBufferSequence<ambiguous_range_of_const> ==
    MutableBuffer<ambiguous_range_of_const>);

// MutableBufferSequence refines ConstBufferSequence, so overloads on
// the two concepts resolve instead of being ambiguous
namespace {

template<ConstBufferSequence B>
constexpr int pick_sequence(B const&) { return 1; }

template<MutableBufferSequence B>
constexpr int pick_sequence(B const&) { return 2; }

} // namespace

static_assert(pick_sequence(const_buffer()) == 1);
static_assert(pick_sequence(mutable_buffer()) == 2);
static_assert(pick_sequence(std::array<converts_to_both, 2>()) == 2);

// The read entry points reject a type that converts only to mutable_buffer
template<class B>
constexpr bool can_read =
    requires(any_read_stream& s, B b)
    {
        s.read_some(b);
        read(s, b);
    };

static_assert(  can_read<converts_to_both>);
static_assert(  can_read<std::array<converts_to_both, 2>>);
static_assert(! can_read<converts_to_mutable_only>);
static_assert(! can_read<std::array<converts_to_mutable_only, 2>>);

// std::ranges concepts for span<const_buffer>

static_assert(std::ranges::range<std::span<const_buffer>>);
static_assert(std::ranges::input_range<std::span<const_buffer>>);
static_assert(std::ranges::forward_range<std::span<const_buffer>>);
static_assert(std::ranges::bidirectional_range<std::span<const_buffer>>);
static_assert(std::ranges::random_access_range<std::span<const_buffer>>);
static_assert(std::ranges::contiguous_range<std::span<const_buffer>>);

// std::ranges concepts for span<mutable_buffer>

static_assert(std::ranges::range<std::span<mutable_buffer>>);
static_assert(std::ranges::input_range<std::span<mutable_buffer>>);
static_assert(std::ranges::forward_range<std::span<mutable_buffer>>);
static_assert(std::ranges::bidirectional_range<std::span<mutable_buffer>>);
static_assert(std::ranges::random_access_range<std::span<mutable_buffer>>);
static_assert(std::ranges::contiguous_range<std::span<mutable_buffer>>);

// std::ranges concepts for array<const_buffer, N>

static_assert(std::ranges::range<std::array<const_buffer, 3>>);
static_assert(std::ranges::input_range<std::array<const_buffer, 3>>);
static_assert(std::ranges::forward_range<std::array<const_buffer, 3>>);
static_assert(std::ranges::bidirectional_range<std::array<const_buffer, 3>>);
static_assert(std::ranges::random_access_range<std::array<const_buffer, 3>>);
static_assert(std::ranges::contiguous_range<std::array<const_buffer, 3>>);

// std::ranges concepts for array<mutable_buffer, N>

static_assert(std::ranges::range<std::array<mutable_buffer, 3>>);
static_assert(std::ranges::input_range<std::array<mutable_buffer, 3>>);
static_assert(std::ranges::forward_range<std::array<mutable_buffer, 3>>);
static_assert(std::ranges::bidirectional_range<std::array<mutable_buffer, 3>>);
static_assert(std::ranges::random_access_range<std::array<mutable_buffer, 3>>);
static_assert(std::ranges::contiguous_range<std::array<mutable_buffer, 3>>);

// std::ranges concepts for 2-element buffer arrays

static_assert(std::ranges::range<std::array<const_buffer, 2>>);
static_assert(std::ranges::bidirectional_range<std::array<const_buffer, 2>>);
static_assert(std::ranges::random_access_range<std::array<const_buffer, 2>>);

static_assert(std::ranges::range<std::array<mutable_buffer, 2>>);
static_assert(std::ranges::bidirectional_range<std::array<mutable_buffer, 2>>);
static_assert(std::ranges::random_access_range<std::array<mutable_buffer, 2>>);

// std::views producing valid ConstBufferSequence

using span_cb = std::span<const_buffer>;
using span_mb = std::span<mutable_buffer>;

// take_view preserves bidirectional + value type
using take_cb = decltype(std::declval<span_cb>() | std::views::take(1));
static_assert(std::ranges::bidirectional_range<take_cb>);
static_assert(std::is_convertible_v<std::ranges::range_value_t<take_cb>, const_buffer>);
static_assert(ConstBufferSequence<take_cb>);

using take_mb = decltype(std::declval<span_mb>() | std::views::take(1));
static_assert(std::ranges::bidirectional_range<take_mb>);
static_assert(MutableBufferSequence<take_mb>);

// drop_view preserves bidirectional + value type
using drop_cb = decltype(std::declval<span_cb>() | std::views::drop(1));
static_assert(std::ranges::bidirectional_range<drop_cb>);
static_assert(ConstBufferSequence<drop_cb>);

using drop_mb = decltype(std::declval<span_mb>() | std::views::drop(1));
static_assert(std::ranges::bidirectional_range<drop_mb>);
static_assert(MutableBufferSequence<drop_mb>);

// reverse_view preserves bidirectional + value type
using rev_cb = decltype(std::declval<span_cb>() | std::views::reverse);
static_assert(std::ranges::bidirectional_range<rev_cb>);
static_assert(ConstBufferSequence<rev_cb>);

using rev_mb = decltype(std::declval<span_mb>() | std::views::reverse);
static_assert(std::ranges::bidirectional_range<rev_mb>);
static_assert(MutableBufferSequence<rev_mb>);

// filter_view is bidirectional on non-const lvalues only and not const-iterable,
// so it does not satisfy ConstBufferSequence.
using filt_cb = decltype(
    std::declval<span_cb>()
        | std::views::filter([](const_buffer b) { return b.size() > 0; }));
static_assert(std::ranges::bidirectional_range<filt_cb>);
static_assert(!ConstBufferSequence<filt_cb>);
static_assert(!ConstBufferSequence<filt_cb const>);

namespace {

// test fixture
template<class T>
struct fixt;

// VFALCO This is a quick hack, need to fix make_buffer
const_buffer buf(std::string_view s) noexcept
{
    return const_buffer(s.data(), s.size());
}

template<>
struct fixt<const_buffer>
{
    const_buffer t;
    fixt(std::string_view pat)
        : t(pat.data(), pat.size())
    {
    }
};

template<>
struct fixt<mutable_buffer>
{
    char data[64];
    mutable_buffer t;
    fixt(std::string_view pat)
        : t(data, pat.size())
    {
        BOOST_CAPY_ASSERT(pat.size()<=sizeof(data));
        pat.copy(data, pat.size());
    }
};

template<>
struct fixt<std::array<const_buffer, 2>>
{
    std::array<const_buffer, 2> t;
    fixt(std::string_view pat)
        : t{{ {buf(pat.substr(0, 3))}, {buf(pat.substr(3))} }}
    {
    }
};

template<>
struct fixt<std::array<mutable_buffer, 2>>
{
    char data[64];
    std::array<mutable_buffer, 2> t;
    fixt(std::string_view pat)
        : t{{{data,3}, {data+3, pat.size()-3}}}
    {
        BOOST_CAPY_ASSERT(pat.size()>=3);
        BOOST_CAPY_ASSERT(pat.size()<=sizeof(data));
        pat.copy(data, pat.size());
    }
};

template<>
struct fixt<std::span<const_buffer,3>>
{
    const_buffer a[3];
    std::span<const_buffer,3> t;
    fixt(std::string_view pat)
        : a{ buf(pat.substr(0, 3)),
             buf(pat.substr(3, pat.size()-8)),
             buf(pat.substr(pat.size()-5)) }
        , t(a)
    {
    }
};

template<>
struct fixt<std::span<mutable_buffer,3>>
{
    char data[64];
    mutable_buffer a[3];
    std::span<mutable_buffer,3> t;
    fixt(std::string_view pat)
        : t([&]
            {
                a[0] = { data+0, 3 };
                a[1] = { data+3, pat.size()-8 };
                a[2] = { data+pat.size()-5, 5 };
                return std::span<mutable_buffer,3>(a);
            }())
    {
        BOOST_CAPY_ASSERT(pat.size()>=8);
        BOOST_CAPY_ASSERT(pat.size()<=sizeof(data));
        pat.copy(data, pat.size());
    }
};

template<>
struct fixt<std::array<const_buffer,3>>
{
    std::array<const_buffer,3> t;
    fixt(std::string_view pat)
        : t{{ buf(pat.substr(0, 3)),
              buf(pat.substr(3, pat.size()-8)),
              buf(pat.substr(pat.size()-5)) }}
    {
    }
};

template<>
struct fixt<std::array<mutable_buffer,3>>
{
    char data[64];
    std::array<mutable_buffer,3> t;
    fixt(std::string_view pat)
        : t([&]
            {
                return std::array<mutable_buffer,3>{{
                    { data+0, 3 },
                    { data+3, pat.size()-8 },
                    { data+pat.size()-5, 5 }}};
            }())
    {
        BOOST_CAPY_ASSERT(pat.size()>=8);
        BOOST_CAPY_ASSERT(pat.size()<=sizeof(data));
        pat.copy(data, pat.size());
    }
};

template<>
struct fixt<const_buffer[3]>
{
    const_buffer t[3];
    fixt(std::string_view pat)
        : t{ buf(pat.substr(0, 3)),
             buf(pat.substr(3, pat.size()-8)),
             buf(pat.substr(pat.size()-5)) }
    {
    }
};

template<>
struct fixt<mutable_buffer[3]>
{
    char data[64];
    mutable_buffer t[3];
    fixt(std::string_view pat)
        : t{ { data+0, 3 },
             { data+3, pat.size()-8 },
             { data+pat.size()-5, 5 }}
    {
        BOOST_CAPY_ASSERT(pat.size()>=8);
        BOOST_CAPY_ASSERT(pat.size()<=sizeof(data));
        pat.copy(data, pat.size());
    }
};

} // (anon)

struct buffer_test
{
    template<class T>
    void testBuffer()
    {
        std::string_view pat = "0123456789abcdef";

        // buffer_size()
        {
            fixt<T> f(pat);
            BOOST_TEST_EQ(buffer_size(f.t), pat.size());
        }

        // copy()
        {
            char data[64];
            mutable_buffer mb(data, sizeof(data));
            fixt<T> f(pat);
            auto const n = buffer_copy(mb, f.t);
            mb = mutable_buffer(mb.data(), n);
            BOOST_TEST_EQ(test::make_string(mb), pat);
        }
    }

    void testBuffers()
    {
        testBuffer<const_buffer>();
        testBuffer<mutable_buffer>();
        testBuffer<std::array<const_buffer, 2>>();
        testBuffer<std::array<mutable_buffer, 2>>();
        testBuffer<std::span<const_buffer,3>>();
        testBuffer<std::span<mutable_buffer,3>>();
        testBuffer<std::array<const_buffer,3>>();
        testBuffer<std::array<mutable_buffer,3>>();
    }

    //--------------------------------------------

    void testConstBuffer()
    {
        // const_buffer()
        BOOST_TEST_EQ(const_buffer().size(), 0);
        BOOST_TEST_EQ(const_buffer().data(), nullptr);

        // const_buffer(void const*, size_t)
        {
            char const* p = "12345";
            const_buffer b( p, 5 );
            BOOST_TEST_EQ(b.data(), p);
            BOOST_TEST_EQ(b.size(), 5);
        }

        // const_buffer(const_buffer)
        {
            char const* p = "12345";
            const_buffer b0( p, 5 );
            const_buffer b(b0);
            BOOST_TEST_EQ(b.data(), p);
            BOOST_TEST_EQ(b.size(), 5);
        }

        // const_buffer(mutable_buffer)
        {
            char buf[6] = "12345";
            mutable_buffer b0( buf, 5 );
            const_buffer b(b0);
            BOOST_TEST_EQ(b.data(), buf);
            BOOST_TEST_EQ(b.size(), 5);
        }

        // operator=(const_buffer)
        {
            char const* p = "12345";
            const_buffer b;
            b = const_buffer(p, 5);
            BOOST_TEST_EQ(b.data(), p);
            BOOST_TEST_EQ(b.size(), 5);
        }

        // std::span
        {
            const_buffer b[3] = {
                const_buffer("123", 3),
                const_buffer("456", 3),
                const_buffer("789", 3)
            };
            std::span<const_buffer const> bs(&b[0], 3);
            test::check_sequence(bs, "123456789");
        }

        // operator+= advances and clamps to size()
        {
            char const* p = "12345";
            const_buffer b(p, 5);
            b += 2;
            BOOST_TEST_EQ(b.data(), p + 2);
            BOOST_TEST_EQ(b.size(), 3);
            b += 100;  // over-advance is clamped
            BOOST_TEST_EQ(b.size(), 0);
        }
    }

    void testMutableBuffer()
    {
        // mutable_buffer()
        BOOST_TEST_EQ(mutable_buffer().size(), 0);

        // mutable_buffer(void const*, size_t)
        {
            char p[6] = "12345";
            mutable_buffer b( p, 5 );
            BOOST_TEST_EQ(b.data(), p);
            BOOST_TEST_EQ(b.size(), 5);
        }

        // mutable_buffer(mutable_buffer)
        {
            char p[6] = "12345";
            mutable_buffer b0( p, 5 );
            mutable_buffer b(b0);
            BOOST_TEST_EQ(b.data(), p);
            BOOST_TEST_EQ(b.size(), 5);
        }

        // mutable_buffer(mutable_buffer)
        {
            char buf[6] = "12345";
            mutable_buffer b0( buf, 5 );
            mutable_buffer b(b0);
            BOOST_TEST_EQ(b.data(), buf);
            BOOST_TEST_EQ(b.size(), 5);
        }

        // operator=(mutable_buffer)
        {
            char p[6] = "12345";
            mutable_buffer b;
            b = mutable_buffer(p, 5);
            BOOST_TEST_EQ(b.data(), p);
            BOOST_TEST_EQ(b.size(), 5);
        }

        // std::span
        {
            char c[10] = "123456789";
            mutable_buffer b[3] = {
                mutable_buffer(c+0, 3),
                mutable_buffer(c+3, 3),
                mutable_buffer(c+6, 3)
            };
            std::span<mutable_buffer const> bs(&b[0], 3);
            test::check_sequence(bs, "123456789");
        }

        // operator+= advances and clamps to size()
        {
            char p[6] = "12345";
            mutable_buffer b(p, 5);
            b += 2;
            BOOST_TEST_EQ(b.data(), p + 2);
            BOOST_TEST_EQ(b.size(), 3);
            b += 100;  // over-advance is clamped
            BOOST_TEST_EQ(b.size(), 0);
        }
    }

    void testSize()
    {
        char data[9];
        for(std::size_t i = 0; i < 3; ++i)
        for(std::size_t j = 0; j < 3; ++j)
        for(std::size_t k = 0; k < 3; ++k)
        {
            const_buffer cb[3] = {
                { data, i },
                { data + i, j },
                { data + i + j, k }
            };
            std::span<const_buffer const> s(cb, 3);
            BOOST_TEST_EQ(
                buffer_size(s), i + j + k);
        }
    }

    void testUserBuffer()
    {
        char data[8] = {};
        user_buffer const ub{ user_buffer::init_t{}, data, 4 };
        BOOST_TEST_EQ(buffer_size(ub), 4);

        std::array<user_buffer, 2> const arr{{
            { user_buffer::init_t{}, data, 4 }, { user_buffer::init_t{}, data + 4, 4 } }};
        BOOST_TEST_EQ(buffer_size(arr), 8);

        char const src[] = "abcdefgh";
        BOOST_TEST_EQ(buffer_copy(arr, const_buffer(src, 8)), 8);
        BOOST_TEST_EQ(std::string_view(data, 8), "abcdefgh");

        detail::consuming_buffers cb(arr);
        cb.consume(5);
        BOOST_TEST_EQ(buffer_size(cb.data()), 3);

        // A single buffer takes precedence over its elements
        converts_to_const_range_of_mutable one;
        one.whole = const_buffer(src, 8);
        one.push_back(mutable_buffer(data, 2));
        BOOST_TEST_EQ(buffer_size(one), 8);
        detail::consuming_buffers one_cb(one);
        one_cb.consume(3);
        BOOST_TEST_EQ(buffer_size(one_cb.data()), 5);

        // Algorithms follow the concepts, however the compiler
        // classifies the type
        char bytes[] = "abcdefgh";
        ambiguous_range_of_const range;
        range.whole = mutable_buffer(bytes, 8);
        range.whole_const = const_buffer(bytes, 8);
        range.push_back(const_buffer(src, 3));
        range.push_back(const_buffer(src + 3, 2));
        constexpr bool single = ConstBuffer<ambiguous_range_of_const>;
        BOOST_TEST_EQ(buffer_size(range), single ? 8 : 5);
        detail::consuming_buffers range_cb(range);
        range_cb.consume(1);
        BOOST_TEST_EQ(buffer_size(range_cb.data()), single ? 7 : 4);
        char out[8] = {};
        BOOST_TEST_EQ(
            buffer_copy(mutable_buffer(out, 8), range), single ? 8 : 5);
        BOOST_TEST_EQ(std::string_view(out, 5), "abcde");
    }

    void testEmpty()
    {
        char data[9] = "12345678";

        // empty const_buffer
        BOOST_TEST(buffers_empty(const_buffer()));
        BOOST_TEST(buffers_empty(const_buffer(data, 0)));

        // non-empty const_buffer
        BOOST_TEST(! buffers_empty(const_buffer(data, 1)));
        BOOST_TEST(! buffers_empty(const_buffer(data, 5)));

        // empty mutable_buffer
        BOOST_TEST(buffers_empty(mutable_buffer()));
        BOOST_TEST(buffers_empty(mutable_buffer(data, 0)));

        // non-empty mutable_buffer
        BOOST_TEST(! buffers_empty(mutable_buffer(data, 1)));
        BOOST_TEST(! buffers_empty(mutable_buffer(data, 5)));

        // empty buffer_pair (both empty)
        {
            std::array<const_buffer, 2> cbp{{ {data, 0}, {data, 0} }};
            BOOST_TEST(buffers_empty(cbp));
        }

        // non-empty buffer_pair (one non-empty)
        {
            std::array<const_buffer, 2> cbp{{ {data, 0}, {data, 3} }};
            BOOST_TEST(! buffers_empty(cbp));
        }
        {
            std::array<const_buffer, 2> cbp{{ {data, 3}, {data, 0} }};
            BOOST_TEST(! buffers_empty(cbp));
        }

        // buffer sequence: all empty
        {
            const_buffer cb[3] = {
                { data, 0 },
                { data, 0 },
                { data, 0 }
            };
            std::span<const_buffer const> s(cb, 3);
            BOOST_TEST(buffers_empty(s));
        }

        // buffer sequence: some empty, one non-empty
        {
            const_buffer cb[3] = {
                { data, 0 },
                { data, 1 },
                { data, 0 }
            };
            std::span<const_buffer const> s(cb, 3);
            BOOST_TEST(! buffers_empty(s));
        }

        // buffer sequence: none empty
        {
            const_buffer cb[3] = {
                { data, 1 },
                { data, 2 },
                { data, 3 }
            };
            std::span<const_buffer const> s(cb, 3);
            BOOST_TEST(! buffers_empty(s));
        }

        // empty span (zero elements)
        {
            std::span<const_buffer const> s;
            BOOST_TEST(buffers_empty(s));
        }
    }

    void testViews()
    {
        char data[9] = "ABCDEFGH";
        const_buffer cb[3] = {
            { data, 3 },
            { data + 3, 3 },
            { data + 6, 2 }
        };
        std::span<const_buffer> bufs(cb, 3);

        // take: first 2 buffers = "ABCDEF"
        {
            auto v = bufs | std::views::take(2);
            BOOST_TEST_EQ(buffer_size(v), 6u);
            BOOST_TEST_EQ(test::make_string(v), "ABCDEF");
        }

        // drop: skip first buffer = "DEFGH"
        {
            auto v = bufs | std::views::drop(1);
            BOOST_TEST_EQ(buffer_size(v), 5u);
            BOOST_TEST_EQ(test::make_string(v), "DEFGH");
        }

        // reverse: buffers in reverse order = "GHDEFABC"
        {
            auto v = bufs | std::views::reverse;
            BOOST_TEST_EQ(buffer_size(v), 8u);
            BOOST_TEST_EQ(test::make_string(v), "GHDEFABC");
        }

        // take + drop composition = middle buffer only
        {
            auto v = bufs | std::views::drop(1) | std::views::take(1);
            BOOST_TEST_EQ(buffer_size(v), 3u);
            BOOST_TEST_EQ(test::make_string(v), "DEF");
        }
    }

    void testConstexpr()
    {
        static constexpr char data[] = "hello";
        constexpr const_buffer cb(data, 5);
        static_assert(cb.size() == 5);
        static_assert(cb.data() == data);
        static_assert(buffer_size(cb) == 5);
        static_assert(!buffers_empty(cb));
        static_assert(buffers_count(cb) == 1);
        static_assert(buffers_front(cb).size() == 5);

        constexpr std::array<const_buffer, 2> cbs{{
            const_buffer(data, 2),
            const_buffer(data + 2, 3) }};
        static_assert(buffer_size(cbs) == 5);
        static_assert(!buffers_empty(cbs));
        static_assert(buffers_count(cbs) == 2);
        static_assert(buffers_front(cbs).size() == 2);

        constexpr const_buffer empty_cb{};
        static_assert(buffer_size(empty_cb) == 0);
        static_assert(buffers_empty(empty_cb));
        static_assert(buffers_count(empty_cb) == 1);

        constexpr auto from_sv = make_buffer(std::string_view("hi"));
        static_assert(from_sv.size() == 2);
        static_assert(buffer_size(from_sv) == 2);

        constexpr auto test_mut = []() {
            char local[4] = {'a', 'b', 'c', 'd'};
            mutable_buffer mb(local, 4);
            return buffer_size(mb) == 4 &&
                !buffers_empty(mb) &&
                buffers_count(mb) == 1 &&
                buffers_front(mb).size() == 4;
        };
        static_assert(test_mut());
    }

    void testBuffersCount()
    {
        char data[8] = "abcdefg";
        BOOST_TEST_EQ(buffers_count(const_buffer(data, 4)), 1u);
        BOOST_TEST_EQ(buffers_count(mutable_buffer(data, 4)), 1u);

        std::array<const_buffer, 3> arr{{
            {data, 2}, {data + 2, 0}, {data + 2, 5} }};
        BOOST_TEST_EQ(buffers_count(arr), 3u);

        std::list<const_buffer> lst(arr.begin(), arr.end());
        BOOST_TEST_EQ(buffers_count(lst), 3u);

        // Sentinel-terminated non-common range
        auto pred = [](const_buffer b) { return b.size() > 0; };
        auto view = arr | std::views::take_while(pred);
        BOOST_TEST_EQ(buffers_count(view), 1u);
    }

    void run()
    {
        testBuffers();
        testConstBuffer();
        testMutableBuffer();
        testSize();
        testUserBuffer();
        testEmpty();
        testViews();
        testConstexpr();
        testBuffersCount();
    }
};

TEST_SUITE(
    buffer_test,
    "boost.capy.buffers.buffer");

} // capy
} // boost
