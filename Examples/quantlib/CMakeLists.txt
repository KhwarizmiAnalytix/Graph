# SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

find_package(QuantLib QUIET)
if(NOT QuantLib_FOUND)
  message(STATUS "QuantLib not found; skipping the QuantLib example")
  return()
endif()

add_executable(xgraph_quantlib main.cpp)
target_link_libraries(xgraph_quantlib PRIVATE XGraph::XGraph QuantLib::QuantLib)

if(COMMAND xgraph_set_target_output_directories)
  xgraph_set_target_output_directories(xgraph_quantlib)
endif()
