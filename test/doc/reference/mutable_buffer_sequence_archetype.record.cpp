//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Reference examples for boost::capy::mutable_buffer_sequence_archetype, injected into its documentation by
// doc/addons/extensions/reference-snippets.lua. Declared in:
//   include/boost/capy/concept/buffer_archetype.hpp

#include "../doc_warnings.hpp"

#include <boost/capy.hpp>

#include <cstddef>

namespace capy = boost::capy;

namespace {

namespace ex_1 {
// tag::example[]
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
