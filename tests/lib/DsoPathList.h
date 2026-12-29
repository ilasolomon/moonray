// Copyright (c) 2026, Gaffer[X] contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <string>

/// Returns a list of DSO folders separated by colons in the form this platform uses.
inline std::string
dsoPathList(std::string path)
{
#if defined(_WIN32)
    std::replace(path.begin(), path.end(), ':', ';'); // Full paths have colons on Windows, so don't give this any
#endif
    return path;
}
