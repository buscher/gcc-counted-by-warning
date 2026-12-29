# Helper function for consuming the counted_by_warning GCC plugin.
#
# This file is included from two places:
#   - the top-level CMakeLists.txt (in-tree consumption via add_subdirectory)
#   - the installed package config (out-of-tree consumption via find_package)
# so that `counted_by_warning_enable()` is available in both setups.

if(COMMAND counted_by_warning_enable)
  return()
endif()

# counted_by_warning_enable(TARGETS <target>...)
#
# Enables the counted_by plugin for each of the given targets by adding
# -fplugin=<path to counted_by_warning.so> to their compile line.  The
# counted_by_warning::plugin target must already exist, i.e. either call
# add_subdirectory() on the plugin's source tree or
# find_package(counted_by_warning REQUIRED) first.
#
# The plugin only loads into the GCC major release it was built against (and
# that release must be >= 16); a warning (not an error) is printed when the
# configured compiler looks incompatible, because the plugin may still be
# intended for a different toolchain used at build time.  This configure-time
# check is only a floor — the authoritative same-major check happens when the
# compiler actually loads the plugin.
function(counted_by_warning_enable)
  cmake_parse_arguments(CBW "" "" "TARGETS" ${ARGN})

  if(NOT CBW_TARGETS)
    message(FATAL_ERROR
        "counted_by_warning_enable: no TARGETS given.\n"
        "Usage: counted_by_warning_enable(TARGETS myapp [otherapp ...])")
  endif()

  if(NOT TARGET counted_by_warning::plugin)
    message(FATAL_ERROR
        "counted_by_warning_enable: the counted_by_warning::plugin target "
        "is not defined.\n"
        "Add the plugin with add_subdirectory() or call "
        "find_package(counted_by_warning REQUIRED) first.")
  endif()

  # Sanity-check the compiler: the plugin loads into GCC only, major >= 16.
  set(_cbw_cc_id "${CMAKE_C_COMPILER_ID}")
  set(_cbw_cc_ver "${CMAKE_C_COMPILER_VERSION}")
  if(NOT _cbw_cc_id)
    set(_cbw_cc_id "${CMAKE_CXX_COMPILER_ID}")
    set(_cbw_cc_ver "${CMAKE_CXX_COMPILER_VERSION}")
  endif()
  if(_cbw_cc_id STREQUAL "GNU")
    if(_cbw_cc_ver VERSION_LESS 16)
      message(WARNING
          "counted_by_warning: compiler is GCC ${_cbw_cc_ver}, but the "
          "plugin requires GCC >= 16 and will refuse to load.")
    endif()
  else()
    message(WARNING
        "counted_by_warning: ${_cbw_cc_id} is not a supported compiler; "
        "the plugin only works with GCC >= 16.")
  endif()

  foreach(_cbw_t IN LISTS CBW_TARGETS)
    if(NOT TARGET "${_cbw_t}")
      message(FATAL_ERROR
          "counted_by_warning_enable: unknown target '${_cbw_t}'.")
    endif()
    target_link_libraries("${_cbw_t}" PRIVATE counted_by_warning::plugin)
  endforeach()
endfunction()