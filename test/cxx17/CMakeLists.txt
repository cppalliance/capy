#
# Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
#
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
#
# Official repository: https://github.com/cppalliance/capy
#

add_executable(boost_capy_tests_cxx17 work.cpp executor.cpp)
target_link_libraries(
    boost_capy_tests_cxx17 PRIVATE
    Boost::capy_test_suite_main)
target_include_directories(
    boost_capy_tests_cxx17 PRIVATE
    ../../include)
set_target_properties(
    boost_capy_tests_cxx17 PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF)

boost_capy_test_suite_discover_tests(boost_capy_tests_cxx17)

add_dependencies(tests boost_capy_tests_cxx17)
