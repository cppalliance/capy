#
# Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
#
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
#
# Official repository: https://github.com/cppalliance/capy
#

# Real BDE integration:
# 1. Use pre-installed bsl + bdl if available on CMAKE_PREFIX_PATH.
# 2. Otherwise build bsl, bslma, bslmt, bdlma, bdlmt from BOOST_CAPY_BDE_SOURCE_DIR
#    (default: sibling ../bde) using BdeBuildSystem (fetched from bloomberg/bde-tools
#    into the build directory if not already installed).

find_package(bsl CONFIG QUIET)
find_package(bdl CONFIG QUIET)

if(bsl_FOUND AND bdl_FOUND)
    set(CAPY_BDE_LIBS bdl bsl)
else()
    set(BOOST_CAPY_BDE_SOURCE_DIR "${PROJECT_SOURCE_DIR}/../bde"
        CACHE PATH "Path to Bloomberg BDE source repository")
    if(NOT EXISTS "${BOOST_CAPY_BDE_SOURCE_DIR}/groups/bsl/CMakeLists.txt")
        message(FATAL_ERROR
            "BOOST_CAPY_BUILD_BDE_EXAMPLES=ON requires installed bsl/bdl or "
            "BOOST_CAPY_BDE_SOURCE_DIR pointing to a BDE checkout "
            "(not found at '${BOOST_CAPY_BDE_SOURCE_DIR}').")
    endif()

    find_package(BdeBuildSystem QUIET)
    if(NOT BdeBuildSystem_FOUND)
        set(_bde_tools_dir "${CMAKE_BINARY_DIR}/_deps/bde-tools")
        if(NOT EXISTS "${_bde_tools_dir}/BdeBuildSystem/BdeBuildSystemConfig.cmake")
            find_package(Git REQUIRED)
            message(STATUS "Cloning bloomberg/bde-tools into ${_bde_tools_dir}...")
            execute_process(
                COMMAND "${GIT_EXECUTABLE}" clone --depth 1 --branch main
                    https://github.com/bloomberg/bde-tools.git "${_bde_tools_dir}"
                RESULT_VARIABLE _bde_tools_rc)
            if(NOT _bde_tools_rc EQUAL 0)
                message(FATAL_ERROR "Failed to clone bloomberg/bde-tools")
            endif()
        endif()
        set(BdeBuildSystem_DIR "${_bde_tools_dir}/BdeBuildSystem")
        find_package(BdeBuildSystem REQUIRED)
    endif()

    # Save parent directory CMake state so BDE build flags never leak to Capy.
    set(_capy_saved_build_testing "${BUILD_TESTING}")
    set(_capy_saved_cxx_standard "${CMAKE_CXX_STANDARD}")
    set(_capy_saved_has_cxx_std FALSE)
    if(DEFINED CMAKE_CXX_STANDARD)
        set(_capy_saved_has_cxx_std TRUE)
    endif()
    set(_capy_saved_cxx_flags "${CMAKE_CXX_FLAGS}")
    set(_capy_saved_c_flags "${CMAKE_C_FLAGS}")

    set(BUILD_TESTING OFF)
    set(SIM_CPP11 OFF CACHE BOOL "Disable sim_cpp11 source regeneration" FORCE)
    enable_language(C)

    if(MSVC)
        set(CMAKE_CXX_STANDARD 17)
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /w -DBSLS_LIBRARYFEATURES_FORCE_ABI_CPP17")
        set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} /w")
    elseif(WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        # Windows Clang uses std::span (C++20) to avoid bslstl_span.h's C++17
        # dynamic_extent enum narrowing collision, plus NOMINMAX and <cstdint>.
        set(CMAKE_CXX_STANDARD 20)
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -w -DNOMINMAX -Wno-c++11-narrowing -include cstdint")
        set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -w -DNOMINMAX")
    else()
        set(CMAKE_CXX_STANDARD 17)
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -w -DBSLS_LIBRARYFEATURES_FORCE_ABI_CPP17")
        set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -w")
    endif()

    set(_capy_bde_sys "")
    if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.25")
        set(_capy_bde_sys SYSTEM)
    endif()

    add_subdirectory(
        "${BOOST_CAPY_BDE_SOURCE_DIR}/thirdparty"
        "${CMAKE_BINARY_DIR}/_deps/bde/thirdparty"
        EXCLUDE_FROM_ALL ${_capy_bde_sys})
    add_subdirectory(
        "${BOOST_CAPY_BDE_SOURCE_DIR}/groups/bsl"
        "${CMAKE_BINARY_DIR}/_deps/bde/groups/bsl"
        EXCLUDE_FROM_ALL ${_capy_bde_sys})
    add_subdirectory(
        "${BOOST_CAPY_BDE_SOURCE_DIR}/groups/bdl"
        "${CMAKE_BINARY_DIR}/_deps/bde/groups/bdl"
        EXCLUDE_FROM_ALL ${_capy_bde_sys})

    # Restore parent CMake state.
    set(BUILD_TESTING "${_capy_saved_build_testing}")
    if(_capy_saved_has_cxx_std)
        set(CMAKE_CXX_STANDARD "${_capy_saved_cxx_standard}")
    else()
        unset(CMAKE_CXX_STANDARD)
    endif()
    set(CMAKE_CXX_FLAGS "${_capy_saved_cxx_flags}")
    set(CMAKE_C_FLAGS "${_capy_saved_c_flags}")

    # Link the exact BDE packages needed (avoiding bdls, which uses MSVC SEH).
    set(CAPY_BDE_LIBS
        bdlmt
        bdlma
        bslmt
        bslma
        bsl)
    if(WIN32)
        list(APPEND CAPY_BDE_LIBS bcrypt ws2_32)
    endif()
endif()

# Strictly C++17 legacy translation unit (no <coroutine> header allowed).
add_library(capy_example_bde_legacy STATIC
    bde_legacy_tu.cpp
    bde_legacy_tu.hpp)

target_include_directories(capy_example_bde_legacy
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
    PRIVATE
        ${PROJECT_SOURCE_DIR}/include)

target_compile_definitions(capy_example_bde_legacy
    PUBLIC
        $<$<PLATFORM_ID:Windows>:NOMINMAX>
        $<$<NOT:$<AND:$<PLATFORM_ID:Windows>,$<CXX_COMPILER_ID:Clang>>>:BSLS_LIBRARYFEATURES_FORCE_ABI_CPP17>
    PRIVATE
        BOOST_CAPY_NO_LIB
        $<IF:$<BOOL:${BUILD_SHARED_LIBS}>,BOOST_CAPY_DYN_LINK,BOOST_CAPY_STATIC_LINK>)

target_link_libraries(capy_example_bde_legacy
    PUBLIC
        ${CAPY_BDE_LIBS}
        Threads::Threads)

if(MSVC)
    target_compile_options(capy_example_bde_legacy PUBLIC /bigobj)
endif()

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
