//
// Copyright (c) 2023 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/buffers/buffer_copy.hpp>

#include <array>
#include <random>
#include <span>
#include <string>
#include <type_traits>
#include <vector>
#include "test_buffers.hpp"

namespace boost {
namespace capy {

// Named types give the function objects one identity across translation
// units, which an inline function in a module interface can expose.
static_assert(std::is_same_v<
    decltype(buffer_copy), buffer_copy_fn const>);

struct buffer_copy_test
{
    void
    testBufferCopy1()
    {
        std::string const s =
            "Howdy partner";
        auto const N = s.size();
        for(std::size_t i = 0;
            i < N; ++i)
        {
            for(std::size_t j = 0;
                j < N; ++j)
            {
                for(std::size_t k = 0;
                    k < N + 2; ++k)
                {
                    std::array<const_buffer, 2> p0{{
                        const_buffer(s.data(), i),
                        const_buffer(s.data() + i, N - i) }};
                    char tmp[13];
                    std::memset(tmp, 0, sizeof(tmp));
                    std::array<mutable_buffer, 2> p1{{
                        mutable_buffer(tmp, j),
                        mutable_buffer(tmp + j, N - j) }};
                    auto const n = buffer_copy(
                        p1, p0, k);
                    BOOST_TEST_LE(n, N);
                    BOOST_TEST_EQ(
                        s.substr(0, n),
                        std::string(tmp, n));
                }
            }
        }
    }

    void
    testBufferCopy2()
    {
        auto const& pat = test_pattern();

        for(std::size_t i = 0;
            i <= pat.size(); ++i)
        {
            for(std::size_t j = 0;
                j <= pat.size(); ++j)
            {
                std::string s;
                s.resize(pat.size());
                const_buffer cb[2] = {
                    { &pat[0], i },
                    { &pat[i],
                        pat.size() - i } };
                mutable_buffer mb[2] = {
                    { &s[0], j },
                    { &s[j],
                        pat.size() - j } };
                auto n = buffer_copy(
                    std::span<mutable_buffer const>(mb, 2),
                    std::span<const_buffer const>(cb, 2));
                BOOST_TEST_EQ(n, pat.size());
                BOOST_TEST_EQ(s, pat);
            }
            for(std::size_t j = 0;
                j <= pat.size(); ++j)
            {
                for(std::size_t k = 0;
                    k <= pat.size(); ++k)
                {
                    std::string s;
                    s.resize(pat.size());
                    const_buffer cb[2] = {
                        { &pat[0], i },
                        { &pat[i],
                            pat.size() - i } };
                    mutable_buffer mb[2] = {
                        { &s[0], j },
                        { &s[j],
                            pat.size() - j } };
                    auto n = buffer_copy(
                        std::span<mutable_buffer const>(mb, 2),
                        std::span<const_buffer const>(cb, 2), k);
                    s.resize(n);
                    BOOST_TEST_EQ(s,
                        pat.substr(0, k));
                }
            }
        }
    }

    void
    testEmptyBufferCopy()
    {
        std::string s = test_pattern();

        // empty source
        {
            const_buffer source{ nullptr, 0 };
            mutable_buffer target{ &s[0], s.size() };

            auto n = buffer_copy(target, source);
            BOOST_TEST_EQ(n, 0);
        }

        // empty target
        {
            const_buffer source{ &s[0], s.size() };
            mutable_buffer target{ nullptr, 0 };

            auto n = buffer_copy(target, source);
            BOOST_TEST_EQ(n, 0);
        }
    }

    // Random sequences of separately allocated buffers, empty ones
    // included, checked against a copy of the flattened bytes. Separate
    // allocations let the sanitizer catch reads or writes that cross a
    // buffer boundary.
    void
    testRandomSequences()
    {
        // Raw engine output is portable; distributions are not.
        std::mt19937 rng(42);
        auto pick = [&](std::size_t bound) -> std::size_t
        {
            return rng() % bound;
        };

        for(int iter = 0; iter < 500; ++iter)
        {
            std::vector<std::string> src_store(pick(6));
            std::vector<const_buffer> src;
            std::string flat_src;
            for(auto& s : src_store)
            {
                s.resize(pick(4) == 0 ? 0 : pick(12));
                for(auto& c : s)
                    c = static_cast<char>('a' + pick(26));
                src.emplace_back(s.data(), s.size());
                flat_src += s;
            }

            std::vector<std::string> dst_store(pick(6));
            std::vector<mutable_buffer> dst;
            std::size_t dst_size = 0;
            for(auto& s : dst_store)
            {
                s.assign(pick(4) == 0 ? 0 : pick(12), '#');
                dst.emplace_back(s.data(), s.size());
                dst_size += s.size();
            }

            std::size_t at_most = std::size_t(-1);
            if(pick(2) == 0)
                at_most = pick(flat_src.size() + 3);

            std::size_t const expected = (std::min)(
                (std::min)(flat_src.size(), dst_size), at_most);
            std::string flat_expected(dst_size, '#');
            flat_expected.replace(0, expected, flat_src, 0, expected);

            std::size_t const n = buffer_copy(dst, src, at_most);
            if(! BOOST_TEST_EQ(n, expected))
                return;

            std::string flat_dst;
            for(auto const& s : dst_store)
                flat_dst += s;
            BOOST_TEST_EQ(flat_dst, flat_expected);
        }
    }

    void
    run()
    {
        testBufferCopy1();
        testBufferCopy2();
        testEmptyBufferCopy();
        testRandomSequences();
    }
};

TEST_SUITE(
    buffer_copy_test,
    "boost.capy.buffers.buffer_copy");

} // capy
} // boost
