// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#ifndef GRAPH_PORTABLE_MACROS_INCLUDED_
#define GRAPH_PORTABLE_MACROS_INCLUDED_

#if defined(_MSC_VER) && _MSC_VER < 1929
#error GRAPH requires MSVC 19.29 or newer for C++20 support
#endif

#if !defined(__clang__) && defined(__GNUC__) && \
    (__GNUC__ < 10)
#error GRAPH requires GCC 10 or newer for C++20 support
#endif

#if defined(__clang__) && (__clang_major__ < 11)
#error GRAPH requires Clang 11 or newer for C++20 support
#endif

#if defined(_MSC_VER)
#define GRAPH_FORCE_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#define GRAPH_FORCE_INLINE inline __attribute__((always_inline))
#else
#define GRAPH_FORCE_INLINE inline
#endif

#if __cplusplus >= 201703L
#define GRAPH_UNUSED [[maybe_unused]]
#elif defined(__GNUC__) || defined(__clang__)
#define GRAPH_UNUSED __attribute__((unused))
#elif defined(_MSC_VER)
#define GRAPH_UNUSED __pragma(warning(suppress : 4100))
#else
#define GRAPH_UNUSED
#endif

#endif  // GRAPH_PORTABLE_MACROS_INCLUDED_
