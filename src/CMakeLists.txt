# SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

# =============================================================================
# Library/XGraph — CMakeLists.txt
#
# Generic dependency-DAG task scheduler: build a graph of type-erased work items
# with declared dependencies (xgraph_builder), then execute it in parallel
# (xgraph_executor), respecting dependency order. The worker threads come from
# Parallel's task queue, which is compiled into XGraph.
# =============================================================================
cmake_minimum_required(VERSION 3.16)

include(lto)
xgraph_lto_compute_default(_lto_default PROFILE SUPPORT)
set(XGRAPH_LTO_MODE "${_lto_default}"
    CACHE STRING "LTO mode for XGraph: off | thin | full | ipo | auto"
)
set_property(CACHE XGRAPH_LTO_MODE PROPERTY STRINGS off thin full ipo auto)

option(XGRAPH_ENABLE_COVERAGE "Enable coverage instrumentation for XGraph" OFF)
option(XGRAPH_ENABLE_TESTING "Build XGraph test suite" ON)
option(XGRAPH_ENABLE_EXAMPLES "Build XGraph example programs" OFF)
option(XGRAPH_ENABLE_GTEST "Enable GoogleTest for XGraph" ON)
option(XGRAPH_ENABLE_BENCHMARK "Enable Google Benchmark for XGraph" OFF)

option(XGRAPH_ENABLE_ICECC
       "Use Icecream (icecc) distributed compiler for XGraph" OFF
)
mark_as_advanced(XGRAPH_ENABLE_ICECC)
option(XGRAPH_ENABLE_CACHE "Enable compiler caching for the XGraph target" ON)
mark_as_advanced(XGRAPH_ENABLE_CACHE)
option(XGRAPH_ENABLE_CLANGTIDY "Enable clang-tidy static analysis for XGraph"
       OFF
)
mark_as_advanced(XGRAPH_ENABLE_CLANGTIDY)
option(XGRAPH_ENABLE_FIX
       "Enable clang-tidy fix-errors and fix options for XGraph" OFF
)
mark_as_advanced(XGRAPH_ENABLE_FIX)
option(XGRAPH_ENABLE_IWYU "Enable include-what-you-use analysis for XGraph" OFF)
mark_as_advanced(XGRAPH_ENABLE_IWYU)
option(XGRAPH_ENABLE_SANITIZER
       "Build XGraph with sanitizer support (Clang/GCC only)" OFF
)
set(XGRAPH_SANITIZER_TYPE "address"
    CACHE STRING
          "XGraph sanitizer type: address, undefined, thread, memory, leak"
)
set_property(
  CACHE XGRAPH_SANITIZER_TYPE PROPERTY STRINGS address undefined thread memory
                                       leak
)
mark_as_advanced(XGRAPH_ENABLE_SANITIZER XGRAPH_SANITIZER_TYPE)
option(XGRAPH_ENABLE_SPELL "Enable check-only spell checking for XGraph" OFF)
mark_as_advanced(XGRAPH_ENABLE_SPELL)
option(XGRAPH_ENABLE_VALGRIND "Execute XGraph test suite with Valgrind" OFF)
mark_as_advanced(XGRAPH_ENABLE_VALGRIND)
set(XGRAPH_LINKER_CHOICE "default"
    CACHE STRING "Linker for XGraph: default, lld, mold, gold, lld-link"
)
set_property(
  CACHE XGRAPH_LINKER_CHOICE PROPERTY STRINGS default lld mold gold lld-link
)
mark_as_advanced(XGRAPH_LINKER_CHOICE)
set(XGRAPH_CACHE_BACKEND "none"
    CACHE STRING
          "XGraph compiler cache backend: none, ccache, sccache, buildcache"
)
set_property(
  CACHE XGRAPH_CACHE_BACKEND PROPERTY STRINGS none ccache sccache buildcache
)
mark_as_advanced(XGRAPH_CACHE_BACKEND)

set(XGRAPH_CXX_STANDARD "20" CACHE STRING
                                   "C++ standard for XGraph. Options: 20 23"
)
set_property(CACHE XGRAPH_CXX_STANDARD PROPERTY STRINGS 20 23)
if(NOT XGRAPH_CXX_STANDARD MATCHES "^(20|23)$")
  message(FATAL_ERROR "XGRAPH_CXX_STANDARD must be one of: 20 23")
endif()

include(CheckCXXSourceCompiles)
include(CheckCXXSourceRuns)
include(CheckSymbolExists)
include(compiler_checks)
include(checks)
include(build_type)
include(platform)
include(cache)
include(CMakeDependentOption)
include(helper_macros)
if(XGRAPH_ENABLE_SANITIZER)
  include(sanitize)
endif()
if(XGRAPH_ENABLE_SPELL)
  include(spell)
endif()
if(XGRAPH_ENABLE_VALGRIND)
  include(valgrind)
endif()
if(XGRAPH_ENABLE_COVERAGE)
  include(coverage)
elseif(MSVC)
  string(APPEND CMAKE_EXE_LINKER_FLAGS " /DEBUG:FULL")
  string(APPEND CMAKE_SHARED_LINKER_FLAGS " /DEBUG:FULL")
endif()

# XGraph's own root, in the source and build trees. CMAKE_SOURCE_DIR and
# CMAKE_BINARY_DIR name the host project's when XGraph is embedded with
# add_subdirectory().
get_filename_component(
  _xgraph_source_root "${CMAKE_CURRENT_SOURCE_DIR}" DIRECTORY
)
get_filename_component(
  _xgraph_binary_root "${CMAKE_CURRENT_BINARY_DIR}" DIRECTORY
)

set(xgraph_headers "")
set(xgraph_sources "")
set(CMAKE_CXX_STANDARD ${XGRAPH_CXX_STANDARD})

file(GLOB_RECURSE xgraph_headers LIST_DIRECTORIES false
     "${_xgraph_source_root}/include/*.h"
)
file(GLOB_RECURSE xgraph_sources LIST_DIRECTORIES false
     "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp"
)
list(FILTER xgraph_headers EXCLUDE REGEX ".*/Testing/.*")
list(FILTER xgraph_sources EXCLUDE REGEX ".*/Testing/.*")

add_library(XGraph ${xgraph_sources} ${xgraph_headers})
target_compile_features(XGraph PUBLIC cxx_std_${XGRAPH_CXX_STANDARD})
xgraph_target_apply_lto(XGraph XGRAPH)
if(XGRAPH_ENABLE_SANITIZER)
  xgraph_configure_sanitizer(XGRAPH)
endif()
xgraph_find_linker(${XGRAPH_LINKER_CHOICE} XGraph XGRAPH_LTO_MODE)
xgraph_target_apply_cache(XGraph XGRAPH_ENABLE_CACHE XGRAPH_CACHE_BACKEND)
xgraph_target_optional_icecc(XGraph XGRAPH_ENABLE_ICECC)

# Parallel is embedded: the one part of it that XGraph uses, its task queue, is
# compiled into XGraph's own library. Consumers neither need nor see Parallel.
# The embedded class has a name of its own, so that a program can also link
# Parallel itself, in any version.
set(_xgraph_parallel_root "${_xgraph_source_root}/ThirdParty/Parallel")
set(_xgraph_parallel_queue
    "${_xgraph_parallel_root}/src/tools/threaded_callback_queue.cpp"
)
if(NOT EXISTS "${_xgraph_parallel_queue}")
  message(
    FATAL_ERROR "ThirdParty/Parallel is missing. Initialize the submodule:\n"
                "  git submodule update --init ThirdParty/Parallel"
  )
endif()
target_sources(XGraph PRIVATE "${_xgraph_parallel_queue}")
set_source_files_properties(
  "${_xgraph_parallel_queue}" PROPERTIES SKIP_LINTING ON
)
target_include_directories(XGraph SYSTEM PRIVATE "${_xgraph_parallel_root}")
target_compile_definitions(
  XGraph PRIVATE PARALLEL_STATIC_DEFINE
                 threaded_callback_queue=xgraph_threaded_callback_queue
)
find_package(Threads REQUIRED)
target_link_libraries(XGraph PUBLIC Threads::Threads)

if(BUILD_SHARED_LIBS)
  target_compile_definitions(
    XGraph PUBLIC XGRAPH_SHARED_DEFINE PRIVATE XGRAPH_BUILDING_DLL
  )
  if(COMMAND xsigma_set_target_output_directories)
    xsigma_set_target_output_directories(XGraph)
  endif()
else()
  target_compile_definitions(XGraph PUBLIC XGRAPH_STATIC_DEFINE)
endif()

add_library(XGraph::XGraph ALIAS XGraph)

source_group(
  TREE "${_xgraph_source_root}" FILES ${xgraph_headers} ${xgraph_sources}
)

set_target_properties(
  XGraph PROPERTIES CXX_STANDARD ${XGRAPH_CXX_STANDARD} CXX_STANDARD_REQUIRED ON
                    CXX_EXTENSIONS OFF
)

if(MSVC)
  target_compile_options(XGraph PRIVATE /WX)
else()
  target_compile_options(XGraph PRIVATE -include cstdlib)
endif()

target_include_directories(
  XGraph
  PUBLIC $<BUILD_INTERFACE:${_xgraph_source_root}/include>
         $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}>
         $<BUILD_INTERFACE:${_xgraph_source_root}/Testing>
         $<BUILD_INTERFACE:${_xgraph_binary_root}/Testing>
         $<INSTALL_INTERFACE:include/XGraph>
)

configure_file(
  "${_xgraph_source_root}/Testing/XGraphTest.h.in"
  "${_xgraph_binary_root}/Testing/XGraphTest.h" @ONLY
)

if(XGRAPH_ENABLE_CLANGTIDY)
  include(clang_tidy)
  xgraph_target_clang_tidy(XGraph ${XGRAPH_ENABLE_FIX})
endif()
if(XGRAPH_ENABLE_IWYU)
  include(iwyu)
  xgraph_apply_iwyu(XGraph)
endif()

install(
  TARGETS XGraph
  EXPORT XGraphTargets
  LIBRARY DESTINATION lib
  ARCHIVE DESTINATION lib
  RUNTIME DESTINATION bin
  INCLUDES
  DESTINATION include/XGraph
)
install(
  DIRECTORY "${_xgraph_source_root}/include/"
  DESTINATION include/XGraph
  FILES_MATCHING
  PATTERN "*.h"
  PATTERN "Testing" EXCLUDE
)

install(
  EXPORT XGraphTargets
  NAMESPACE XGraph::
  FILE XGraphTargets.cmake
  DESTINATION lib/cmake/XGraph
)

# --- CMake Package Configuration Files ---
# Only generated/installed for a standalone XGraph build: PROJECT_VERSION
# (consumed by write_basic_package_version_file below) reflects XGraph's own
# version only when XGraph's own project() call ran (see root CMakeLists.txt).
# When XGraph is embedded via add_subdirectory(), the host project owns its own
# packaging.
if(XGRAPH_STANDALONE)
  include(CMakePackageConfigHelpers)

  configure_package_config_file(
    "${_xgraph_source_root}/Cmake/XGraphConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/XGraphConfig.cmake"
    INSTALL_DESTINATION lib/cmake/XGraph
  )

  write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/XGraphConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion
  )

  install(FILES "${CMAKE_CURRENT_BINARY_DIR}/XGraphConfig.cmake"
                "${CMAKE_CURRENT_BINARY_DIR}/XGraphConfigVersion.cmake"
          DESTINATION lib/cmake/XGraph
  )
endif()

if(XGRAPH_ENABLE_TESTING)
  add_subdirectory(
    ${_xgraph_source_root}/Testing/Cxx ${_xgraph_binary_root}/Testing/Cxx
  )
endif()
if(XGRAPH_ENABLE_VALGRIND AND XGRAPH_ENABLE_TESTING)
  xgraph_apply_valgrind_timeouts()
endif()

message("")
message("******** XGraph module (CMake flags) ********")
message("  Cxx standard         : ${XGRAPH_CXX_STANDARD}")
message("  Cache                : ${XGRAPH_ENABLE_CACHE}")
message("  Cache backend        : ${XGRAPH_CACHE_BACKEND}")
message("  Icecc                : ${XGRAPH_ENABLE_ICECC}")
xgraph_print_lto_linker_summary(XGRAPH)
message("  Coverage             : ${XGRAPH_ENABLE_COVERAGE}")
message("  Testing              : ${XGRAPH_ENABLE_TESTING}")
message("  Gtest                : ${XGRAPH_ENABLE_GTEST}")
message("  Benchmark            : ${XGRAPH_ENABLE_BENCHMARK}")
message("  Clang-tidy           : ${XGRAPH_ENABLE_CLANGTIDY}")
message("  Sanitizer            : ${XGRAPH_ENABLE_SANITIZER}")
message("  Valgrind             : ${XGRAPH_ENABLE_VALGRIND}")
message("  Parallel             : embedded (task queue)")
message("")
