// Copyright (c) 2026, Gaffer[X] contributors
// SPDX-License-Identifier: Apache-2.0

// Macros for marking the static data of a library which other libraries use, including through inline functions.
// Windows needs this for data. Functions are exported without it, because of CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS.

#pragma once

#if defined(_WIN32)
#define MOONRAY_EXPORT __declspec(dllexport)
#define MOONRAY_IMPORT __declspec(dllimport)
#else
#define MOONRAY_EXPORT
#define MOONRAY_IMPORT
#endif

// CMake defines `<library>_EXPORTS` while building that library.
#if defined(common_mcrt_util_EXPORTS)
#define MOONRAY_MCRT_UTIL_API MOONRAY_EXPORT
#else
#define MOONRAY_MCRT_UTIL_API MOONRAY_IMPORT
#endif

#if defined(rendering_mcrt_common_EXPORTS)
#define MOONRAY_MCRT_COMMON_API MOONRAY_EXPORT
#else
#define MOONRAY_MCRT_COMMON_API MOONRAY_IMPORT
#endif

#if defined(rendering_pbr_EXPORTS)
#define MOONRAY_PBR_API MOONRAY_EXPORT
#else
#define MOONRAY_PBR_API MOONRAY_IMPORT
#endif

#if defined(rendering_shading_EXPORTS)
#define MOONRAY_SHADING_API MOONRAY_EXPORT
#else
#define MOONRAY_SHADING_API MOONRAY_IMPORT
#endif
