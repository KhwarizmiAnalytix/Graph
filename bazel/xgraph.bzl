# SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

load("//bazel:xsigma.bzl", "xsigma_copts", "xsigma_defines", "xsigma_linkopts")

# C++ standard for XGraph — mirrors CMake XGRAPH_CXX_STANDARD (default: 20)
XGRAPH_CXX_STD = "c++20"

def xgraph_copts():
    return xsigma_copts(cxx_std = XGRAPH_CXX_STD)

def xgraph_defines():
    """Returns compile definitions for XGraph.

    XGraph has no backend-specific XGRAPH_HAS_* toggles of its own (unlike
    Parallel) — only the shared/static export macro, added by BUILD.bazel's
    select() on top of this. Project-wide flags come from xsigma_defines().
    """
    return xsigma_defines()

def xgraph_linkopts():
    return xsigma_linkopts()
