//
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Reference examples for boost::capy::mutable_buffer_archetype, injected into its documentation by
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
template<capy::MutableBufferSequence MB>
capy::mutable_buffer head_buffer(MB const& buffers)
{
    return capy::buffers_front(buffers);
}
template capy::mutable_buffer head_buffer(capy::mutable_buffer_archetype const&);
template capy::mutable_buffer head_buffer(capy::mutable_buffer_sequence_archetype const&);

// 2. Check both single-buffer and range cases in a custom source concept:
template<typename T>
concept MyReadable =
    requires(
        T& source,
        capy::mutable_buffer_archetype single,
        capy::mutable_buffer_sequence_archetype seq)
    {
        source.read(single);
        source.read(seq);
    };
// end::example[]
} // namespace ex_1

} // namespace
