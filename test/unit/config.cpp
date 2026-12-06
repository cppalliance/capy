//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/detail/config.hpp>

static_assert(BOOST_CAPY_CXX_VERSION >= 202002L);
static_assert(BOOST_CAPY_HAS_COROUTINES == 1);
static_assert(BOOST_CAPY_HAS_CONCEPTS == 1);
