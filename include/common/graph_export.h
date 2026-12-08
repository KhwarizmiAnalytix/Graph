// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#if defined(GRAPH_STATIC_DEFINE)
#define GRAPH_API
#define GRAPH_VISIBILITY

#elif defined(GRAPH_SHARED_DEFINE)
#if defined(_WIN32) || defined(__CYGWIN__)
#ifdef GRAPH_BUILDING_DLL
#define GRAPH_API __declspec(dllexport)
#else
#define GRAPH_API __declspec(dllimport)
#endif
#define GRAPH_VISIBILITY
#elif defined(__GNUC__) && __GNUC__ >= 4
#define GRAPH_API __attribute__((visibility("default")))
#define GRAPH_VISIBILITY __attribute__((visibility("default")))
#else
#define GRAPH_API
#define GRAPH_VISIBILITY
#endif

#else
#define GRAPH_API
#define GRAPH_VISIBILITY
#endif
