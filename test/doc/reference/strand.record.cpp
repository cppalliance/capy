//
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Reference examples for boost::capy::strand, injected into its documentation by
// doc/addons/extensions/reference-snippets.lua. Declared in:
//   include/boost/capy/ex/strand.hpp
//
// The tagged regions are what the reference renders; the includes,
// suppressions and namespaces around them are scaffolding. Each region gets
// its own namespace so that examples which reuse a name still compile.

#include "../doc_warnings.hpp"

#include <boost/capy.hpp>

#include <utility>

namespace capy = boost::capy;

namespace {

namespace ex_1 {
// tag::example[]
void post_three(capy::thread_pool& pool,
    capy::coro_chain c1, capy::coro_chain c2, capy::coro_chain c3)
{
    capy::strand sd(pool.get_executor());  // CTAD deduces the executor type

    sd.post(std::move(c1));
    sd.post(std::move(c2));
    sd.post(std::move(c3));
}
// end::example[]
} // namespace ex_1

} // namespace
