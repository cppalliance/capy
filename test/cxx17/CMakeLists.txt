#
# Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
#
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
#
# Official repository: https://github.com/cppalliance/capy
#

add_executable(boost_capy_tests_cxx17 work.cpp executor.cpp buffers.cpp)
target_link_libraries(
    boost_capy_tests_cxx17 PRIVATE
    Boost::capy_test_suite_main)
target_include_directories(
    boost_capy_tests_cxx17 PRIVATE
    ../../include)
boost_capy_warnings_as_errors(boost_capy_tests_cxx17)
set_target_properties(
    boost_capy_tests_cxx17 PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF)

boost_capy_test_suite_discover_tests(boost_capy_tests_cxx17)
add_dependencies(tests boost_capy_tests_cxx17)

# C++17-compiled boost_capy library linked by a C++20 consumer.
# Skipped under coverage builds because compiling src/*.cpp twice (C++17 and
# C++20) emits duplicate .gcda records that lcov rejects.
string(TOUPPER "${CMAKE_BUILD_TYPE}" BOOST_CAPY_CXX17_BUILD_TYPE_UPPER)
set(BOOST_CAPY_CXX17_COVERAGE_FLAGS
    "${CMAKE_CXX_FLAGS} ${CMAKE_C_FLAGS}"
    "${CMAKE_CXX_FLAGS_${BOOST_CAPY_CXX17_BUILD_TYPE_UPPER}}"
    "${CMAKE_C_FLAGS_${BOOST_CAPY_CXX17_BUILD_TYPE_UPPER}}"
    "${CMAKE_EXE_LINKER_FLAGS} ${CMAKE_SHARED_LINKER_FLAGS}"
    "$ENV{CXXFLAGS} $ENV{CFLAGS} $ENV{LDFLAGS}")
if(NOT BOOST_CAPY_CXX17_COVERAGE_FLAGS MATCHES
        "(--coverage|-fprofile-arcs|-ftest-coverage|-fprofile-instr-generate)")
    add_library(boost_capy_cxx17_lib STATIC ${BOOST_CAPY_SOURCES})
    target_include_directories(
        boost_capy_cxx17_lib
        PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
        PRIVATE $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}>)
    target_compile_definitions(
        boost_capy_cxx17_lib
        PUBLIC BOOST_CAPY_NO_LIB BOOST_CAPY_STATIC_LINK
        PRIVATE BOOST_CAPY_SOURCE)
    target_link_libraries(
        boost_capy_cxx17_lib PUBLIC
        Threads::Threads)
    set_target_properties(
        boost_capy_cxx17_lib PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF)

    add_executable(boost_capy_tests_cxx17_to_cxx20 cross_cxx20.cpp)
    target_link_libraries(
        boost_capy_tests_cxx17_to_cxx20 PRIVATE
        boost_capy_cxx17_lib
        Boost::capy_test_suite_main)
    if(BOOST_CAPY_HAS_EXPERIMENTAL_LIBRARY)
        target_compile_options(boost_capy_tests_cxx17_to_cxx20 PRIVATE -fexperimental-library)
        target_link_options(boost_capy_tests_cxx17_to_cxx20 PRIVATE -fexperimental-library)
    endif()
    set_target_properties(
        boost_capy_tests_cxx17_to_cxx20 PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF)

    boost_capy_test_suite_discover_tests(boost_capy_tests_cxx17_to_cxx20)
    add_dependencies(tests boost_capy_tests_cxx17_to_cxx20)
endif()

# C++17 translation unit linked against C++20-compiled Boost::capy.
# Disable inlining and test both object link orders so COMDAT symbol collisions
# between C++17 and C++20 inline templates are caught even in Release builds.
set(BOOST_CAPY_NO_INLINE_OPTS
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-fno-inline>
    $<$<CXX_COMPILER_ID:MSVC>:/Ob0>)

add_library(boost_capy_cxx17_obj OBJECT cross_cxx17_tu.cpp)
target_include_directories(
    boost_capy_cxx17_obj PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
target_compile_definitions(
    boost_capy_cxx17_obj PRIVATE
    BOOST_CAPY_NO_LIB
    $<IF:$<BOOL:${BUILD_SHARED_LIBS}>,BOOST_CAPY_DYN_LINK,BOOST_CAPY_STATIC_LINK>)
target_compile_options(
    boost_capy_cxx17_obj PRIVATE
    ${BOOST_CAPY_NO_INLINE_OPTS})
set_target_properties(
    boost_capy_cxx17_obj PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF)

add_library(boost_capy_cxx20_driver_obj OBJECT cross_cxx20_driver.cpp)
target_link_libraries(
    boost_capy_cxx20_driver_obj PRIVATE
    Boost::capy
    Boost::capy_test_suite_main)
target_compile_options(
    boost_capy_cxx20_driver_obj PRIVATE
    ${BOOST_CAPY_NO_INLINE_OPTS})
set_target_properties(
    boost_capy_cxx20_driver_obj PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF)

add_executable(
    boost_capy_tests_cxx20_to_cxx17
    $<TARGET_OBJECTS:boost_capy_cxx17_obj>
    $<TARGET_OBJECTS:boost_capy_cxx20_driver_obj>)
target_link_libraries(
    boost_capy_tests_cxx20_to_cxx17 PRIVATE
    Boost::capy
    Boost::capy_test_suite_main)
set_target_properties(
    boost_capy_tests_cxx20_to_cxx17 PROPERTIES
    LINKER_LANGUAGE CXX
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF)

boost_capy_test_suite_discover_tests(boost_capy_tests_cxx20_to_cxx17)
add_dependencies(tests boost_capy_tests_cxx20_to_cxx17)

add_executable(
    boost_capy_tests_cxx20_to_cxx17_rev
    $<TARGET_OBJECTS:boost_capy_cxx20_driver_obj>
    $<TARGET_OBJECTS:boost_capy_cxx17_obj>)
target_link_libraries(
    boost_capy_tests_cxx20_to_cxx17_rev PRIVATE
    Boost::capy
    Boost::capy_test_suite_main)
set_target_properties(
    boost_capy_tests_cxx20_to_cxx17_rev PROPERTIES
    LINKER_LANGUAGE CXX
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF)

boost_capy_test_suite_discover_tests(
    boost_capy_tests_cxx20_to_cxx17_rev
    TEST_SUFFIX ".rev")
add_dependencies(tests boost_capy_tests_cxx20_to_cxx17_rev)
