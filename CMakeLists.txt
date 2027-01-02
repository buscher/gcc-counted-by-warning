# CMake project for the GCC `counted_by` bounds-checking plugin.
#
# Two toolchain modes are supported:
#
# 1. System GCC (the default, needs no configuration).  A GCC >= 16 C++
#    compiler is located automatically and the plugin is compiled against
#    the internal headers that ship with it (found via
#    `<compiler> -print-file-name=plugin`).  The test suite then runs with
#    the matching system C compiler:
#
#      cmake -S . -B build
#      cmake --build build
#      ctest --test-dir build
#
# 2. A specific GCC source+build tree (opt-in).  Use this when the system
#    GCC is too old, when its plugin headers are not installed, or when
#    developing against GCC itself.  Both variables must be given together:
#
#      cmake -S . -B build \
#            -DGCC_SOURCE_DIR=/path/to/gcc \
#            -DGCC_BUILD_DIR=/path/to/gcc/build/gcc
#
# Other projects can consume the plugin two ways (see README.md):
#
#   1. add_subdirectory this tree, then link the INTERFACE target:
#        add_subdirectory(gcc-counted-by-warning)
#        target_link_libraries(myapp PRIVATE counted_by_warning::plugin)
#
#   2. install once, then find_package it:
#        cmake --install build --prefix /path/to/install
#        find_package(counted_by_warning REQUIRED)
#        counted_by_warning_enable(TARGETS myapp)

cmake_minimum_required(VERSION 3.16)

# ---------------------------------------------------------------------------
# Toolchain mode selection.
#
# GCC_SOURCE_DIR/GCC_BUILD_DIR may be passed via -D (cache entries) or as
# plain variables by a parent project using this tree via add_subdirectory().
# Both must be set together, or both left out (=> system mode).  This has to
# happen before project(), because system mode picks CMAKE_CXX_COMPILER up
# front and CMake requires that variable to be set before the first
# project() call.
# ---------------------------------------------------------------------------
foreach(_cbw_var GCC_SOURCE_DIR GCC_BUILD_DIR)
    if(DEFINED ${_cbw_var})
        set(_cbw_given_${_cbw_var} "${${_cbw_var}}")
    else()
        set(_cbw_given_${_cbw_var} "")
    endif()
endforeach()

if(_cbw_given_GCC_SOURCE_DIR AND _cbw_given_GCC_BUILD_DIR)
    set(CBW_TOOLCHAIN_MODE "tree")
elseif(NOT _cbw_given_GCC_SOURCE_DIR AND NOT _cbw_given_GCC_BUILD_DIR)
    set(CBW_TOOLCHAIN_MODE "system")
else()
    message(FATAL_ERROR
        "counted_by_warning: GCC_SOURCE_DIR and GCC_BUILD_DIR must be "
        "specified together, or both omitted.\n"
        "  GCC_SOURCE_DIR = '${_cbw_given_GCC_SOURCE_DIR}'\n"
        "  GCC_BUILD_DIR  = '${_cbw_given_GCC_BUILD_DIR}'\n"
        "Omit both to build against the system GCC >= 16 installation, or "
        "point them at a GCC >= 16 source+build tree:\n"
        "  cmake -S . -B build \\\n"
        "        -DGCC_SOURCE_DIR=/path/to/gcc \\\n"
        "        -DGCC_BUILD_DIR=/path/to/gcc/build/gcc")
endif()

# ---------------------------------------------------------------------------
# System mode: locate a GCC >= 16 C++ compiler and its internal plugin
# headers.  A candidate compiler is acceptable when
#   - it is GCC (the version banner mentions the Free Software Foundation),
#   - its major version is >= 16 (the plugin refuses older compilers), and
#   - `<compiler> -print-file-name=plugin` resolves to a directory whose
#     include/ contains the internal headers the plugin needs.
# ---------------------------------------------------------------------------
function(_cbw_validate_gcc comp out_ok out_includedir)
    set(${out_ok} FALSE PARENT_SCOPE)

    # Must be GCC, not clang or another compiler.
    execute_process(COMMAND "${comp}" --version
                    OUTPUT_VARIABLE _cbw_verout ERROR_QUIET
                    RESULT_VARIABLE _cbw_rc)
    if(NOT "${_cbw_rc}" STREQUAL "0" OR
       NOT _cbw_verout MATCHES "Free Software Foundation")
        return()
    endif()

    # Major version >= 16.  -dumpversion prints "16" on some distros and
    # "16.2.1" on others; take the leading integer.
    execute_process(COMMAND "${comp}" -dumpversion
                    OUTPUT_VARIABLE _cbw_dumpver ERROR_QUIET
                    RESULT_VARIABLE _cbw_rc)
    if(NOT "${_cbw_rc}" STREQUAL "0")
        return()
    endif()
    string(STRIP "${_cbw_dumpver}" _cbw_dumpver)
    string(REGEX MATCH "^([0-9]+)" _cbw_major "${_cbw_dumpver}")
    if(_cbw_major STREQUAL "" OR _cbw_major LESS 16)
        return()
    endif()

    # Internal plugin headers.
    execute_process(COMMAND "${comp}" -print-file-name=plugin
                    OUTPUT_VARIABLE _cbw_pdir ERROR_QUIET
                    RESULT_VARIABLE _cbw_rc)
    if(NOT "${_cbw_rc}" STREQUAL "0")
        return()
    endif()
    string(STRIP "${_cbw_pdir}" _cbw_pdir)
    # Note: IS_ABSOLUTE does not dereference a bare variable name — the
    # value must be passed quoted.
    if(NOT IS_ABSOLUTE "${_cbw_pdir}")
        # The driver could not resolve a plugin directory.
        return()
    endif()
    set(_cbw_incdir "${_cbw_pdir}/include")
    foreach(_h gcc-plugin.h config.h system.h coretypes.h tree.h gimple.h
               gimple-iterator.h tree-pass.h context.h diagnostic.h
               hash-map.h basic-block.h function.h safe-ctype.h line-map.h
               options.h)
        if(NOT EXISTS "${_cbw_incdir}/${_h}")
            return()
        endif()
    endforeach()

    set(${out_ok} TRUE PARENT_SCOPE)
    set(${out_includedir} "${_cbw_incdir}" PARENT_SCOPE)
endfunction()

if(CBW_TOOLCHAIN_MODE STREQUAL "system")
    if(CMAKE_CXX_COMPILER)
        # An explicit choice (-DCMAKE_CXX_COMPILER=... or a parent project's
        # selection): honour it and fail loudly if it cannot build the
        # plugin, rather than silently substituting another compiler.
        set(_cbw_cands "${CMAKE_CXX_COMPILER}")
        set(_cbw_explicit TRUE)
    else()
        set(_cbw_cands "")
        find_program(_cbw_gpp NAMES g++)
        if(_cbw_gpp)
            list(APPEND _cbw_cands "${_cbw_gpp}")
        endif()
        find_program(_cbw_cpp NAMES c++)
        if(_cbw_cpp)
            list(APPEND _cbw_cands "${_cbw_cpp}")
        endif()
    endif()

    set(_cbw_ok FALSE)
    foreach(_cand IN LISTS _cbw_cands)
        _cbw_validate_gcc("${_cand}" _cand_ok _cand_inc)
        if(_cand_ok)
            set(_cbw_host_compiler "${_cand}")
            set(CBW_GCC_PLUGIN_INCLUDEDIR "${_cand_inc}")
            set(_cbw_ok TRUE)
            break()
        endif()
    endforeach()

    if(NOT _cbw_ok)
        if(_cbw_explicit)
            message(FATAL_ERROR
                "counted_by_warning: the configured compiler "
                "'${CMAKE_CXX_COMPILER}' cannot build the plugin.\n"
                "It must be GCC >= 16 with the internal plugin headers "
                "installed (check '<compiler> -print-file-name=plugin').\n"
                "Alternatively, omit the compiler choice, or configure "
                "against a GCC >= 16 source+build tree:\n"
                "  cmake -S . -B build \\\n"
                "        -DGCC_SOURCE_DIR=/path/to/gcc \\\n"
                "        -DGCC_BUILD_DIR=/path/to/gcc/build/gcc")
        else()
            message(FATAL_ERROR
                "counted_by_warning: no suitable GCC >= 16 C++ compiler "
                "found.\n"
                "Tried: ${_cbw_cands}\n"
                "Install GCC >= 16 (its plugin headers usually ship with "
                "the compiler), or configure against a GCC >= 16 source+build "
                "tree:\n"
                "  cmake -S . -B build \\\n"
                "        -DGCC_SOURCE_DIR=/path/to/gcc \\\n"
                "        -DGCC_BUILD_DIR=/path/to/gcc/build/gcc")
        endif()
    endif()

    # Use the located compiler for this project (must be set before
    # project()).
    set(CMAKE_CXX_COMPILER "${_cbw_host_compiler}")
endif()

project(gcc_counted_by_warning VERSION 1.0.0 LANGUAGES C CXX)

# ---------------------------------------------------------------------------
# Tree mode: make the two paths visible in ccmake and overridable on the
# command line.  The cache entries are only created when the variables are
# not already defined, so a parent project's plain variables are not
# shadowed by empty cache defaults.
# ---------------------------------------------------------------------------
if(CBW_TOOLCHAIN_MODE STREQUAL "tree")
    if(NOT DEFINED GCC_SOURCE_DIR)
        set(GCC_SOURCE_DIR ""
            CACHE PATH "Path to the GCC source tree (top level, contains gcc/, include/)")
    endif()
    if(NOT DEFINED GCC_BUILD_DIR)
        set(GCC_BUILD_DIR ""
            CACHE PATH "Path to the GCC build tree's gcc/ subdirectory (contains config.h, options.h, ...)")
    endif()

    # Derived include directories.
    set(GCC_SRC_GCC_DIR "${GCC_SOURCE_DIR}/gcc")
    set(GCC_TOP_INCLUDE "${GCC_SOURCE_DIR}/include")
    set(GCC_LIBCPP_INC  "${GCC_SOURCE_DIR}/libcpp/include")

    # Sanity checks: make sure the trees look right and report a clear error.
    set(_required_headers
        "${GCC_BUILD_DIR}/config.h"
        "${GCC_SRC_GCC_DIR}/gcc-plugin.h"
        "${GCC_SRC_GCC_DIR}/gimple.h"
        "${GCC_SRC_GCC_DIR}/tree-pass.h"
        "${GCC_TOP_INCLUDE}/safe-ctype.h"
        "${GCC_LIBCPP_INC}/line-map.h")

    set(_missing "")
    foreach(_h IN LISTS _required_headers)
        if(NOT EXISTS "${_h}")
            list(APPEND _missing "${_h}")
        endif()
    endforeach()
    if(_missing)
        message(FATAL_ERROR
            "counted_by_warning: required GCC headers were not found.\n"
            "Check that GCC_SOURCE_DIR and GCC_BUILD_DIR point at a valid "
            "GCC >= 16 source+build tree.\n"
            "Missing:\n  ${_missing}")
    endif()
endif()

# ---------------------------------------------------------------------------
# The plugin.
# ---------------------------------------------------------------------------
add_library(counted_by_warning MODULE
    src/counted_by.cc)

target_compile_features(counted_by_warning PRIVATE cxx_std_17)

if(CBW_TOOLCHAIN_MODE STREQUAL "tree")
    target_include_directories(counted_by_warning PRIVATE
        "${GCC_BUILD_DIR}"      # config.h, options.h, gt-*.h, ...
        "${GCC_SRC_GCC_DIR}"    # tree.h, gimple.h, tree-pass.h, ...
        "${GCC_TOP_INCLUDE}"    # safe-ctype.h, ...
        "${GCC_LIBCPP_INC}")    # line-map.h, ...
else()
    # System mode: the compiler's plugin include directory holds every
    # internal header the plugin needs (config.h included).
    target_include_directories(counted_by_warning PRIVATE
        "${CBW_GCC_PLUGIN_INCLUDEDIR}")
endif()

target_compile_definitions(counted_by_warning PRIVATE IN_GCC)

# GCC internals are built without RTTI and position independent code; match
# that.  Unresolved GCC symbols are resolved from cc1 at plugin load time, so
# we must NOT link against libgcc/libstdc++ nor pass --no-undefined.
# -Wall -Wextra are on by default to keep the plugin warning-clean; both are
# understood by GCC and Clang, the only compilers this project supports.
target_compile_options(counted_by_warning PRIVATE
    -fPIC -fno-rtti -fno-exceptions -Wall -Wextra)

set_target_properties(counted_by_warning PROPERTIES
    PREFIX ""
    SUFFIX ".so"
    OUTPUT_NAME "counted_by_warning"
    # A plugin is dlopen()ed by the compiler; keep it self-contained.
    LINK_FLAGS_SEARCH_PATH ""
    SOVERSION "")

# Make sure we do not try to "link" against the compiler itself.
set_target_properties(counted_by_warning PROPERTIES
    LINKER_LANGUAGE CXX
    # Do not add default link libraries that could pull in libstdc++.
    )

# ---------------------------------------------------------------------------
# Consumer-facing interface target.
# ---------------------------------------------------------------------------
# `counted_by_warning::plugin` is an INTERFACE target that adds
# -fplugin=<path to the built plugin> to the compile line of anything that
# links it.  It is usable both inside this build (add_subdirectory) and from
# an installed package (find_package, see below).
add_library(counted_by_warning_plugin INTERFACE)
add_library(counted_by_warning::plugin ALIAS counted_by_warning_plugin)

target_compile_options(counted_by_warning_plugin INTERFACE
    "-fplugin=$<TARGET_FILE:counted_by_warning>")

# Building a target that uses the plugin must build the plugin first.
add_dependencies(counted_by_warning_plugin counted_by_warning)

# Convenience function `counted_by_warning_enable()`.  Defined here so it is
# also available inside this tree; the installed package config includes the
# same module for consumers.
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/CountedByWarning.cmake)

# ---------------------------------------------------------------------------
# Installation (for consumption via find_package).
# ---------------------------------------------------------------------------
# The plugin is a self-contained shared object; consumers need nothing but
# the package config, the helper module, and the .so itself.
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(CBW_CONFIG_INSTALL_DIR "${CMAKE_INSTALL_LIBDIR}/cmake/counted_by_warning")

install(TARGETS counted_by_warning
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/counted_by_warning-config-version.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)

# The config locates the plugin relative to its own directory (both live
# under the install prefix), which survives relocation and DESTDIR installs.
set(CBW_LIB_INSTALL_DIR "${CMAKE_INSTALL_LIBDIR}")
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/counted_by_warning-config.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/counted_by_warning-config.cmake"
    INSTALL_DESTINATION "${CBW_CONFIG_INSTALL_DIR}")

install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/counted_by_warning-config.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/counted_by_warning-config-version.cmake"
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CountedByWarning.cmake"
        DESTINATION "${CBW_CONFIG_INSTALL_DIR}")

# ---------------------------------------------------------------------------
# Tests.
# ---------------------------------------------------------------------------
option(CBW_RUN_TESTS "Add CTest cases that compile the test suite with the plugin" ON)

if(CBW_RUN_TESTS)
    enable_testing()

    # Compiler used to compile the tests.  It must be able to load the
    # plugin, i.e. be the same GCC installation the plugin was built
    # against.
    if(CBW_TOOLCHAIN_MODE STREQUAL "tree")
        # Prefer the just-built xgcc next to the build tree, fall back to
        # the compiler that built this project.
        find_program(CBW_XGCC
            NAMES xgcc
            HINTS "${GCC_BUILD_DIR}" "${GCC_BUILD_DIR}/../../gcc"
            NO_DEFAULT_PATH)
        if(NOT CBW_XGCC)
            # Fall back: use the compiler that built this project.
            set(CBW_XGCC "${CMAKE_C_COMPILER}")
        endif()
        # Directory that must be passed via -B so xgcc finds its support files.
        get_filename_component(CBW_XGCC_BINDIR "${CBW_XGCC}" DIRECTORY)
    else()
        # System mode: use the system C compiler from the same installation
        # that provided the plugin headers (sibling of the C++ compiler the
        # plugin was built with).
        get_filename_component(_cbw_cxx_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
        find_program(CBW_XGCC
            NAMES gcc
            HINTS "${_cbw_cxx_dir}"
            NO_DEFAULT_PATH)
        if(NOT CBW_XGCC)
            find_program(CBW_XGCC NAMES gcc cc)
        endif()
        # A system compiler needs no -B flag.
        set(CBW_XGCC_BINDIR "")
    endif()

    set(CBW_PLUGIN "$<TARGET_FILE:counted_by_warning>")
    set(CBW_CHECK_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_warnings.sh")

    # add_cbw_test(<name> <source.c> <expected_warning_count> [OPTS O0 O1 ...]
    #              [EXTRA <space-separated extra compiler flags>])
    # OPTS entries are bare optimization-level names (no leading dash); the
    # leading '-' is added here.  Default is a single -O1 run.  EXTRA options
    # are passed through to the compiler (e.g. sanitizer flags).
    function(add_cbw_test name src expected)
        cmake_parse_arguments(ARG "" "" "OPTS;EXTRA" ${ARGN})
        if(NOT ARG_OPTS)
            set(ARG_OPTS "O1")
        endif()
        foreach(o IN LISTS ARG_OPTS)
            add_test(NAME ${name}.${o}
                COMMAND ${CBW_CHECK_SCRIPT}
                        "${CBW_XGCC}" "${CBW_XGCC_BINDIR}"
                        "${CBW_PLUGIN}"
                        "${CMAKE_CURRENT_SOURCE_DIR}/${src}"
                        "${expected}" "-${o}" ${ARG_EXTRA})
        endforeach()
    endfunction()

    # Optimization levels exercised for every test case.  -O0 is included on
    # purpose: it is the default build mode and historically the pass was
    # anchored on a pass that only runs at -O1+, so -O0 must stay covered.
    set(CBW_OPT_LEVELS O0 O1 O2)

    # Cases using `counted_by` on flexible-array members.
    add_cbw_test(fam_warn_const        tests/fam/warn_const.c        1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(fam_warn_minus        tests/fam/warn_minus.c        1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(fam_warn_plus         tests/fam/warn_plus.c         1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(fam_warn_len          tests/fam/warn_len.c          1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(fam_warn_esize        tests/fam/warn_esize.c        1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(fam_warn_shortcircuit tests/fam/warn_shortcircuit.c 1 OPTS ${CBW_OPT_LEVELS})

    add_cbw_test(fam_safe_const        tests/fam/safe_const.c        0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(fam_safe_minus        tests/fam/safe_minus.c        0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(fam_safe_zero         tests/fam/safe_zero.c         0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(fam_safe_noaccess     tests/fam/safe_noaccess.c     0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(fam_safe_esize        tests/fam/safe_esize.c        0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(fam_safe_realloc      tests/fam/safe_realloc.c      0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(fam_safe_unguarded    tests/fam/safe_unguarded.c    0 OPTS ${CBW_OPT_LEVELS})

    # Cases using `counted_by` on *pointer* fields.
    add_cbw_test(warn_const        tests/warn_const.c        1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_minus        tests/warn_minus.c        1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_plus         tests/warn_plus.c         1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_len          tests/warn_len.c          1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_esize        tests/warn_esize.c        1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_shortcircuit tests/warn_shortcircuit.c 1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_varindex       tests/warn_varindex.c       1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_pointer_offset tests/warn_pointer_offset.c 1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_u32read        tests/warn_u32read.c        1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_memcmp         tests/warn_memcmp.c         1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_upper_guard    tests/warn_upper_guard.c    1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_range_guard    tests/warn_range_guard.c    1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_u32cast        tests/warn_u32cast.c        1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_early_return   tests/warn_early_return.c   1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_early_return_chain tests/warn_early_return_chain.c 1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_le_return      tests/warn_le_return.c      1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_nonzero_check  tests/warn_nonzero_check.c  1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_zero_access    tests/warn_zero_access.c    1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_ne_zero        tests/warn_ne_zero.c        1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_assert         tests/warn_assert.c         1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_store          tests/warn_store.c          1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_memcpy_size    tests/warn_memcpy_size.c    1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_loop_off_by_one tests/warn_loop_off_by_one.c 1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_loop_break_guard tests/warn_loop_break_guard.c 1 OPTS ${CBW_OPT_LEVELS})
    # Strided loop (i += 2): ptr[i] stays in bounds (guard covers it),
    # ptr[i + 1] reaches past the guard on the final iteration.
    add_cbw_test(safe_loop_step2 tests/safe_loop_step2.c 0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_loop_step_plus_one tests/warn_loop_step_plus_one.c 1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_cast_access  tests/warn_cast_access.c   1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_varsize_memcpy tests/warn_varsize_memcpy.c 1 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_early_return_cap tests/warn_early_return_cap.c 2 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_memchr       tests/warn_memchr.c       2 OPTS ${CBW_OPT_LEVELS})

    add_cbw_test(safe_const        tests/safe_const.c        0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(safe_minus        tests/safe_minus.c        0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(safe_zero         tests/safe_zero.c         0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(safe_noaccess     tests/safe_noaccess.c     0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(safe_esize        tests/safe_esize.c        0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(safe_realloc      tests/safe_realloc.c      0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(safe_unguarded    tests/safe_unguarded.c    0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(safe_trim         tests/safe_trim.c         0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(safe_u32read      tests/safe_u32read.c      0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(safe_loop         tests/safe_loop.c         0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(safe_or_chain     tests/safe_or_chain.c     0 OPTS ${CBW_OPT_LEVELS})

    # Two counted-by buffers in one function: the guarded-but-insufficient
    # flag is scoped per length field, so a guard on one length never marks
    # accesses of the other as checked (warn case: the guarded p access
    # still reports; the unguarded q access stays silent).
    add_cbw_test(safe_two_fields   tests/safe_two_fields.c   0 OPTS ${CBW_OPT_LEVELS})
    add_cbw_test(warn_two_fields   tests/warn_two_fields.c   1 OPTS ${CBW_OPT_LEVELS})

    # Interprocedural guard / inlining gap (tests/inlining_gap.c): the guard
    # `len >= 2` lives in the caller, the off-by-one ptr[2] access in a
    # helper.  Detection depends on whether the helper was inlined before the
    # analysis pass runs: -O0 keeps the call (silent), -O1 inlines it only
    # after the pass ran (still silent, even though the final code is
    # inlined), -O2 inlines before the pass (the access is reported).  Same
    # source registered twice because the expected count differs per level.
    add_cbw_test(inlining_gap_silent  tests/inlining_gap.c 0 OPTS O0 O1)
    add_cbw_test(inlining_gap_reported tests/inlining_gap.c 1 OPTS O2)

    # Sanitizer regression: with -fsanitize=address,undefined the compiler
    # reshapes index handling (duplicated SSA index names, .UBSAN_CHECK_ADD
    # internal calls for signed arithmetic, address-computation statements
    # next to real accesses).  The diagnostics must come out identical to a
    # plain build — same warnings, no extras, no crashes.
    add_cbw_test(warn_sanitizers tests/warn_sanitizers.c 3
                 OPTS ${CBW_OPT_LEVELS} EXTRA "-fsanitize=address,undefined")
    add_cbw_test(safe_sanitizers tests/safe_sanitizers.c 0
                 OPTS ${CBW_OPT_LEVELS} EXTRA "-fsanitize=address,undefined")
endif()

# ---------------------------------------------------------------------------
message(STATUS "counted_by_warning:")
if(CBW_TOOLCHAIN_MODE STREQUAL "tree")
    message(STATUS "  toolchain      = GCC source+build tree")
    message(STATUS "  GCC_SOURCE_DIR = ${GCC_SOURCE_DIR}")
    message(STATUS "  GCC_BUILD_DIR  = ${GCC_BUILD_DIR}")
else()
    message(STATUS "  toolchain      = system GCC installation")
    message(STATUS "  plugin headers = ${CBW_GCC_PLUGIN_INCLUDEDIR}")
    message(STATUS "  plugin host    = ${CMAKE_CXX_COMPILER}")
endif()
if(CBW_RUN_TESTS)
    message(STATUS "  test compiler  = ${CBW_XGCC}")
endif()
message(STATUS "  plugin output  = ${CMAKE_CURRENT_BINARY_DIR}/counted_by_warning.so")
