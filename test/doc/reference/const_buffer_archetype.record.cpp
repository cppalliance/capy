//
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Reference examples for boost::capy::const_buffer_archetype, injected into its documentation by
// doc/addons/extensions/reference-snippets.lua. Declared in:
//   include/boost/capy/concept/buffer_archetype.hpp
//
// The tagged regions are what the reference renders; the includes,
// suppressions and namespaces around them are scaffolding. Each region gets
// its own namespace so that examples which reuse a name still compile.

#include "../doc_warnings.hpp"

#include <boost/capy.hpp>

#include <cassert>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace capy = boost::capy;

namespace {

namespace ex_1 {
// tag::example[]
// 1. Instantiate a generic algorithm to check both its constraints and body:
template<capy::ConstBufferSequence CB>
std::size_t total_bytes(CB const& buffers)
{
    return capy::buffer_size(buffers);
}
template std::size_t total_bytes(capy::const_buffer_archetype const&);
template std::size_t total_bytes(capy::const_buffer_sequence_archetype const&);

// 2. Check both single-buffer and range cases in a custom sink concept:
template<typename T>
concept MyWritable =
    requires(
        T& sink,
        capy::const_buffer_archetype single,
        capy::const_buffer_sequence_archetype seq)
    {
        sink.write(single);
        sink.write(seq);
    };
// end::example[]
} // namespace ex_1

} // namespace
