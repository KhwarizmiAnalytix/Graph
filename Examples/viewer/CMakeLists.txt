# SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

add_executable(xgraph_viewer main.cpp xgraph_trace.cpp)
target_link_libraries(xgraph_viewer PRIVATE XGraph::XGraph)
target_include_directories(xgraph_viewer PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

if(COMMAND xgraph_set_target_output_directories)
  xgraph_set_target_output_directories(xgraph_viewer)
endif()
