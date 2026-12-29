# Standalone CMake project showing how to consume the counted_by_warning
# GCC plugin from another codebase.  This is the "source-tree integration"
# flavour: the plugin is built from its source tree via add_subdirectory()
# and consumed through the exported `counted_by_warning::plugin` target.
#
# Configure and build.  By default the plugin is built against the system
# GCC >= 16 installation — no paths needed:
#
#   cmake -S . -B build
#   cmake --build build          # prints the counted-by-bounds warning
#   ./build/cbw_example          # the program runs fine (build-time lint)
#
# To build the plugin against a specific GCC source+build tree instead,
# pass both variables on the configure line:
#
#   cmake -S . -B build \
#         -DGCC_SOURCE_DIR=/path/to/gcc \
#         -DGCC_BUILD_DIR=/path/to/gcc/build/gcc
#
# There is also the "installed package" flavour (find_package), which
# requires installing the plugin project once first — see the project
# README, "Integrating into other CMake projects".

cmake_minimum_required(VERSION 3.16)

# Optional: point these at a GCC >= 16 source+build tree to have the plugin
# built from it.  When both are omitted, the plugin uses the system GCC
# >= 16 installation (its own CMake picks the compiler and headers).
set(GCC_SOURCE_DIR ""
    CACHE PATH "Path to the GCC source tree (top level, contains gcc/, include/)")
set(GCC_BUILD_DIR ""
    CACHE PATH "Path to the GCC build tree's gcc/ subdirectory (contains config.h, options.h, ...)")

# The plugin only loads into the GCC it was built against, so when a build
# tree was given, prefer the xgcc next to it unless a compiler was chosen
# explicitly.  (In system mode the default C compiler is already a matching
# GCC, so nothing needs to be done.)
if(NOT DEFINED CMAKE_C_COMPILER AND GCC_BUILD_DIR)
    find_program(CBW_EXAMPLE_XGCC
        NAMES xgcc
        HINTS "${GCC_BUILD_DIR}"
        NO_DEFAULT_PATH)
    if(CBW_EXAMPLE_XGCC)
        set(CMAKE_C_COMPILER "${CBW_EXAMPLE_XGCC}")
        # xgcc needs -B to locate cc1 and its support files in a build tree.
        set(CMAKE_C_FLAGS "-B${GCC_BUILD_DIR}/ ${CMAKE_C_FLAGS}")
    endif()
endif()

project(cbw_cmake_example LANGUAGES C)

# Where the plugin project lives.  Defaults to this repository's top
# level (the example ships inside it); override with
# -DCBW_SOURCE_DIR=/path/to/checkout to use a different copy.
if(NOT DEFINED CBW_SOURCE_DIR)
    set(CBW_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../..")
endif()
if(NOT EXISTS "${CBW_SOURCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR
        "CBW_SOURCE_DIR does not point at the counted_by_warning "
        "project: '${CBW_SOURCE_DIR}'")
endif()

# The plugin's own test suite is not needed here.
set(CBW_RUN_TESTS OFF)

add_subdirectory("${CBW_SOURCE_DIR}" counted_by_warning)

add_executable(cbw_example main.c)

# Functions defined inside add_subdirectory() are not visible to the
# parent project, so pull in the helper module first (this is the one
# extra line the source-tree flavour needs; see the project README).
include("${CBW_SOURCE_DIR}/cmake/CountedByWarning.cmake")

# Option A: the helper function.  It links the plugin into the target and
# sanity-checks that the configured compiler is GCC >= 16.
counted_by_warning_enable(TARGETS cbw_example)

# Option B (equivalent, no helper needed): link the exported target
# directly — it adds -fplugin=<path to the built .so> to the compile line:
#
#   target_link_libraries(cbw_example PRIVATE counted_by_warning::plugin)