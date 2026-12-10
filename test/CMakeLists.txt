#
# Copyright (c) 2025 Mohammad Nejati
# Copyright (c) 2026 Michael Vandeberg
#
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
#
# Official repository: https://github.com/cppalliance/capy
#

if(NOT TARGET tests)
    add_custom_target(tests)
    set_property(TARGET tests PROPERTY FOLDER Dependencies)
endif()

# The test Jamfiles set <warnings>extra and <warnings-as-errors>on, and the
# b2 legs are hard CI gates. Mirror that posture on the CMake test targets
# so a CMake build fails on the same warnings; a build that cannot fail on
# warnings is not a check of the headers it compiles.
function(boost_capy_warnings_as_errors target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    endif()
endfunction()

add_subdirectory(unit)
add_subdirectory(cxx17)
add_subdirectory(no_rtti)
add_subdirectory(doc)
