#
# Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
#
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
#
# Official repository: https://github.com/cppalliance/capy
#

# Strictly C++17 legacy translation unit (no <coroutine> header allowed).
add_library(capy_example_bde_legacy STATIC
    bde_legacy_tu.cpp
    bde_legacy_tu.hpp
    bde_mock_runtime.hpp)

target_include_directories(capy_example_bde_legacy
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
    PRIVATE
        ${PROJECT_SOURCE_DIR}/include)

target_compile_definitions(capy_example_bde_legacy
    PRIVATE
        BOOST_CAPY_NO_LIB
        $<IF:$<BOOL:${BUILD_SHARED_LIBS}>,BOOST_CAPY_DYN_LINK,BOOST_CAPY_STATIC_LINK>)

target_link_libraries(capy_example_bde_legacy
    PUBLIC
        Threads::Threads)

set_target_properties(capy_example_bde_legacy PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    FOLDER "examples/bde")

function(capy_add_bde_demo target source)
    add_executable(${target} ${source})
    target_link_libraries(${target}
        PRIVATE
            capy_example_bde_legacy
            Boost::capy)
    if(BOOST_CAPY_HAS_EXPERIMENTAL_LIBRARY)
        target_compile_options(${target} PRIVATE -fexperimental-library)
        target_link_options(${target} PRIVATE -fexperimental-library)
    endif()
    set_target_properties(${target} PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "examples/bde")
    add_test(NAME ${target} COMMAND ${target})
endfunction()

capy_add_bde_demo(capy_example_bde_demo_1 demo_1_cxx17_work_queue.cpp)
capy_add_bde_demo(capy_example_bde_demo_2 demo_2_callback_bridge.cpp)
capy_add_bde_demo(capy_example_bde_demo_3 demo_3_arena_and_teardown.cpp)
capy_add_bde_demo(capy_example_bde_demo_4 demo_4_sender_coexistence.cpp)
