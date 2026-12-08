//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that buffer headers compile and work under C++17.
#include <boost/capy/buffers.hpp>
#include <boost/capy/buffers/buffer_copy.hpp>
#include <boost/capy/buffers/buffers_front.hpp>
#include <boost/capy/buffers/buffers_iterator.hpp>
#include <boost/capy/buffers/make_buffer.hpp>
#include <boost/capy/concept/const_buffer_sequence.hpp>
#include <boost/capy/concept/mutable_buffer_sequence.hpp>
#include <boost/capy/detail/consuming_buffers.hpp>
#include <boost/capy/detail/slice_of.hpp>

#include "test_suite.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <list>
#include <string>
#include <string_view>
#include <vector>

#if BOOST_CAPY_CXX_VERSION != 201703L
# error "test/cxx17/buffers.cpp must be compiled as C++17"
#endif

#if BOOST_CAPY_HAS_CONCEPTS
# error "C++20 concepts must not be enabled in test/cxx17/buffers.cpp"
#endif

namespace boost {
namespace capy {

namespace {

struct non_const_seq_cxx17
{
    const_buffer bufs[2];
    const_buffer* begin() noexcept { return bufs; }
    const_buffer* end() noexcept { return bufs + 2; }
};

struct non_const_mut_seq_cxx17
{
    mutable_buffer bufs[2];
    mutable_buffer* begin() noexcept { return bufs; }
    mutable_buffer* end() noexcept { return bufs + 2; }
};

static_assert(!detail::is_const_buffer_sequence<non_const_seq_cxx17>::value);
static_assert(!detail::is_mutable_buffer_sequence<non_const_mut_seq_cxx17>::value);

} // namespace

struct buffers_cxx17_test
{
    void
    testBuffersAndMakeBuffer()
    {
        char arr[8] = {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h'};
        auto mb = make_buffer(arr);
        static_assert(std::is_same_v<decltype(mb), mutable_buffer>);
        BOOST_TEST_EQ(mb.size(), 8u);
        BOOST_TEST(mb.data() == arr);

        auto mb_clamped = make_buffer(arr, 4);
        BOOST_TEST_EQ(mb_clamped.size(), 4u);

        const_buffer cb = mb;
        BOOST_TEST_EQ(cb.size(), 8u);
        cb += 3;
        BOOST_TEST_EQ(cb.size(), 5u);
        BOOST_TEST(cb.data() == arr + 3);

        auto lit = make_buffer("hi");
        static_assert(std::is_same_v<decltype(lit), const_buffer>);
        BOOST_TEST_EQ(lit.size(), 3u);

        std::string_view sv = "hello";
        auto svb = make_buffer(sv, 3);
        static_assert(std::is_same_v<decltype(svb), const_buffer>);
        BOOST_TEST_EQ(svb.size(), 3u);

        std::vector<char> vec = {'1', '2', '3', '4'};
        auto vb = make_buffer(vec);
        static_assert(std::is_same_v<decltype(vb), mutable_buffer>);
        BOOST_TEST_EQ(vb.size(), 4u);

        std::vector<char> const& cvec = vec;
        auto cvb = make_buffer(cvec);
        static_assert(std::is_same_v<decltype(cvb), const_buffer>);
        BOOST_TEST_EQ(cvb.size(), 4u);
    }

    void
    testSequencesCopyFront()
    {
        char a[4] = {};
        char b[6] = {};
        std::array<mutable_buffer, 2> dest{
            mutable_buffer(a, sizeof(a)),
            mutable_buffer(b, sizeof(b))};

        std::string_view s1 = "hello";
        std::string_view s2 = "world";
        std::vector<const_buffer> src{
            make_buffer(s1),
            make_buffer(s2)};

        BOOST_TEST_EQ(buffers_count(dest), 2u);
        BOOST_TEST_EQ(buffer_size(dest), 10u);
        BOOST_TEST(!buffers_empty(dest));
        BOOST_TEST_EQ(buffers_front(dest).size(), 4u);
        BOOST_TEST_EQ(buffers_front(src).size(), 5u);

        std::vector<const_buffer> empty_seq;
        BOOST_TEST(buffers_empty(empty_seq));
        BOOST_TEST_EQ(buffers_front(empty_seq).size(), 0u);

        auto n = buffer_copy(dest, src);
        BOOST_TEST_EQ(n, 10u);
        BOOST_TEST_EQ(std::string_view(a, 4), "hell");
        BOOST_TEST_EQ(std::string_view(b, 6), "oworld");

        char c[3] = {};
        auto m = buffer_copy(mutable_buffer(c, sizeof(c)), src, 2);
        BOOST_TEST_EQ(m, 2u);
        BOOST_TEST_EQ(std::string_view(c, 2), "he");
    }

    void
    testIteratorAndConsuming()
    {
        std::array<const_buffer, 2> bufs{
            make_buffer(std::string_view("GET / HTTP/1.1\r")),
            make_buffer(std::string_view("\n\r\nbody"))};

        char const crlfcrlf[] = "\r\n\r\n";
        auto first = buffers_begin(bufs);
        auto last = buffers_end(bufs);
        BOOST_TEST(first < last);
        BOOST_TEST(first != last);
        BOOST_TEST_EQ(last - first, 22);

        auto it = std::search(first, last, crlfcrlf, crlfcrlf + 4);
        BOOST_TEST(it != last);
        BOOST_TEST_EQ(it - first, 14);
        BOOST_TEST_EQ(*(it + 4), 'b');
        --it;
        BOOST_TEST_EQ(*it, '1');

        std::list<const_buffer> lbufs(bufs.begin(), bufs.end());
        detail::consuming_buffers cb(lbufs);
        BOOST_TEST_EQ(buffer_size(cb.data()), 22u);
        cb.consume(18);
        BOOST_TEST_EQ(buffer_size(cb.data()), 4u);

        char out[4] = {};
        BOOST_TEST_EQ(buffer_copy(make_buffer(out), cb.data()), 4u);
        BOOST_TEST_EQ(std::string_view(out, 4), "body");

        auto single_buf = make_buffer(std::string_view("abcd"));
        detail::consuming_buffers single(single_buf);
        single.consume(2);
        BOOST_TEST_EQ(single.data().size(), 2u);
    }

    void
    run()
    {
        testBuffersAndMakeBuffer();
        testSequencesCopyFront();
        testIteratorAndConsuming();
    }
};

TEST_SUITE(
    buffers_cxx17_test,
    "boost.capy.cxx17.buffers");

} // namespace capy
} // namespace boost
