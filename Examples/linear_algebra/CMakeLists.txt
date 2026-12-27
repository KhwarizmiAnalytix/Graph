# SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

add_executable(xgraph_linear_algebra main.cpp)
target_link_libraries(xgraph_linear_algebra PRIVATE XGraph::XGraph)

if(COMMAND xgraph_set_target_output_directories)
  xgraph_set_target_output_directories(xgraph_linear_algebra)
endif()
