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

add_subdirectory(unit)
add_subdirectory(cxx17)
add_subdirectory(no_rtti)
add_subdirectory(doc)
