// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#ifndef XGRAPH_PORTABLE_MACROS_INCLUDED_
#define XGRAPH_PORTABLE_MACROS_INCLUDED_

#if defined(_MSC_VER) && _MSC_VER < 1929
#error XGRAPH requires MSVC 19.29 or newer for C++20 support
#endif

#if !defined(__clang__) && defined(__GNUC__) && (__GNUC__ < 10)
#error XGRAPH requires GCC 10 or newer for C++20 support
#endif

#if defined(__clang__) && (__clang_major__ < 11)
#error XGRAPH requires Clang 11 or newer for C++20 support
#endif

#if defined(_MSC_VER)
#define XGRAPH_FORCE_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#define XGRAPH_FORCE_INLINE inline __attribute__((always_inline))
#else
#define XGRAPH_FORCE_INLINE inline
#endif

#if __cplusplus >= 201703L
#define XGRAPH_UNUSED [[maybe_unused]]
#elif defined(__GNUC__) || defined(__clang__)
#define XGRAPH_UNUSED __attribute__((unused))
#elif defined(_MSC_VER)
#define XGRAPH_UNUSED __pragma(warning(suppress : 4100))
#else
#define XGRAPH_UNUSED
#endif

#endif  // XGRAPH_PORTABLE_MACROS_INCLUDED_
