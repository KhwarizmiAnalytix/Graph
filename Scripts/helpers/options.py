# SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

"""Supported, documented setup options. Arbitrary build-tool flags are rejected."""

from typing import Any

OPTIONS: list[dict[str, Any]] = [
    {"name": "shared", "cache": "BUILD_SHARED_LIBS", "kind": "bool"},
    {
        "name": "compile-commands",
        "cache": "CMAKE_EXPORT_COMPILE_COMMANDS",
        "kind": "bool",
    },
    {
        "name": "install-includedir",
        "cache": "CMAKE_INSTALL_INCLUDEDIR",
        "kind": "string",
    },
    {"name": "install-libdir", "cache": "CMAKE_INSTALL_LIBDIR", "kind": "string"},
    {"name": "prefix-path", "cache": "CMAKE_PREFIX_PATH", "kind": "string"},
    {
        "name": "cache-backend",
        "cache": "GRAPH_CACHE_BACKEND",
        "kind": "enum",
        "choices": ["none", "ccache", "sccache", "buildcache"],
    },
    {"name": "cxx-standard", "cache": "GRAPH_CXX_STANDARD", "kind": "string"},
    {"name": "benchmark", "cache": "GRAPH_ENABLE_BENCHMARK", "kind": "bool"},
    {"name": "cache", "cache": "GRAPH_ENABLE_CACHE", "kind": "bool"},
    {"name": "clangtidy", "cache": "GRAPH_ENABLE_CLANGTIDY", "kind": "bool"},
    {"name": "coverage", "cache": "GRAPH_ENABLE_COVERAGE", "kind": "bool"},
    {"name": "examples", "cache": "GRAPH_ENABLE_EXAMPLES", "kind": "bool"},
    {"name": "fix", "cache": "GRAPH_ENABLE_FIX", "kind": "bool"},
    {"name": "gtest", "cache": "GRAPH_ENABLE_GTEST", "kind": "bool"},
    {"name": "icecc", "cache": "GRAPH_ENABLE_ICECC", "kind": "bool"},
    {"name": "iwyu", "cache": "GRAPH_ENABLE_IWYU", "kind": "bool"},
    {"name": "sanitizer", "cache": "GRAPH_ENABLE_SANITIZER", "kind": "bool"},
    {"name": "spell", "cache": "GRAPH_ENABLE_SPELL", "kind": "bool"},
    {"name": "testing", "cache": "GRAPH_ENABLE_TESTING", "kind": "bool"},
    {"name": "valgrind", "cache": "GRAPH_ENABLE_VALGRIND", "kind": "bool"},
    {"name": "linker-choice", "cache": "GRAPH_LINKER_CHOICE", "kind": "string"},
    {
        "name": "lto-mode",
        "cache": "GRAPH_LTO_MODE",
        "kind": "enum",
        "choices": ["off", "thin", "full", "ipo", "auto"],
    },
    {"name": "sanitizer-types", "cache": "GRAPH_SANITIZER_TYPE", "kind": "string"},
]
