// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#if defined(XGRAPH_STATIC_DEFINE)
#define XGRAPH_API
#define XGRAPH_VISIBILITY

#elif defined(XGRAPH_SHARED_DEFINE)
#if defined(_WIN32) || defined(__CYGWIN__)
#ifdef XGRAPH_BUILDING_DLL
#define XGRAPH_API __declspec(dllexport)
#else
#define XGRAPH_API __declspec(dllimport)
#endif
#define XGRAPH_VISIBILITY
#elif defined(__GNUC__) && __GNUC__ >= 4
#define XGRAPH_API __attribute__((visibility("default")))
#define XGRAPH_VISIBILITY __attribute__((visibility("default")))
#else
#define XGRAPH_API
#define XGRAPH_VISIBILITY
#endif

#else
#define XGRAPH_API
#define XGRAPH_VISIBILITY
#endif
