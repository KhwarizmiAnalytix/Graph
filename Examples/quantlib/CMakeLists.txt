# SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

find_package(QuantLib QUIET)
set(_xgraph_quantlib_found FALSE)
if(QuantLib_FOUND AND TARGET QuantLib::QuantLib)
  set(_xgraph_quantlib_found TRUE)
else()
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    # Do not use IMPORTED_TARGET: QuantLib's .pc file injects -std=c++17, which
    # would override this project's C++20 requirement. Homebrew accepts
    # QuantLib; Debian/Ubuntu ships quantlib.pc.
    pkg_check_modules(QuantLib QUIET QuantLib)
    if(NOT QuantLib_FOUND)
      pkg_check_modules(QuantLib QUIET quantlib)
    endif()
    if(QuantLib_FOUND)
      set(_xgraph_quantlib_found TRUE)
    endif()
  endif()
endif()

if(NOT _xgraph_quantlib_found)
  message(STATUS "QuantLib not found; skipping the QuantLib example")
  return()
endif()

add_executable(xgraph_quantlib main.cpp)
if(TARGET QuantLib::QuantLib)
  target_link_libraries(
    xgraph_quantlib PRIVATE XGraph::XGraph QuantLib::QuantLib
  )
else()
  target_include_directories(
    xgraph_quantlib SYSTEM PRIVATE ${QuantLib_INCLUDE_DIRS}
  )
  target_link_directories(xgraph_quantlib PRIVATE ${QuantLib_LIBRARY_DIRS})
  target_link_libraries(
    xgraph_quantlib PRIVATE XGraph::XGraph ${QuantLib_LIBRARIES}
  )
endif()
find_path(XGRAPH_BOOST_INCLUDE_DIR boost/config.hpp)
if(XGRAPH_BOOST_INCLUDE_DIR)
  target_include_directories(
    xgraph_quantlib SYSTEM PRIVATE ${XGRAPH_BOOST_INCLUDE_DIR}
  )
endif()

if(COMMAND xgraph_set_target_output_directories)
  xgraph_set_target_output_directories(xgraph_quantlib)
endif()
