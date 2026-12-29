// Copyright (c) 2026, Gaffer[X] contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <scene_rdl2/common/platform/Platform.h>

#include <embree4/rtcore.h>

#include <cmath>
#include <limits>

namespace moonray {
namespace mcrt_common {

// MoonRay relies on Embree skipping rays which contain NaNs, infinities or huge values. Embree only does that if it
// was built with EMBREE_IGNORE_INVALID_RAYS, and one which is shared with other software (such as Gaffer's) may not
// have been. So we make the same test as Embree (RayK::valid()) before calling it. A ray which fails must be left as
// it is, which means that it didn't hit anything.

// Embree's FLT_LARGE. Also in EmbreeRay.isph.
constexpr float sEmbreeMaxRayValue = 1.844E18f;

finline bool
isValidEmbreeRay(float orgX, float orgY, float orgZ, float dirX, float dirY, float dirZ, float tnear, float tfar)
{
    // These comparisons are false for NaN. Infinite distances are valid.
    return std::abs(orgX) <= sEmbreeMaxRayValue &&
           std::abs(orgY) <= sEmbreeMaxRayValue &&
           std::abs(orgZ) <= sEmbreeMaxRayValue &&
           std::abs(dirX) <= sEmbreeMaxRayValue &&
           std::abs(dirY) <= sEmbreeMaxRayValue &&
           std::abs(dirZ) <= sEmbreeMaxRayValue &&
           std::abs(tnear) <= std::numeric_limits<float>::infinity() &&
           std::abs(tfar) <= std::numeric_limits<float>::infinity();
}

finline bool
isValidEmbreeRay(const RTCRay& ray)
{
    return isValidEmbreeRay(ray.org_x, ray.org_y, ray.org_z, ray.dir_x, ray.dir_y, ray.dir_z, ray.tnear, ray.tfar);
}

// For ray packets (RTCRay4, RTCRay8 and RTCRay16)
template <typename RayPacket>
finline bool
isValidEmbreeRay(const RayPacket& rays, int lane)
{
    return isValidEmbreeRay(rays.org_x[lane], rays.org_y[lane], rays.org_z[lane],
                            rays.dir_x[lane], rays.dir_y[lane], rays.dir_z[lane],
                            rays.tnear[lane], rays.tfar[lane]);
}

} // namespace mcrt_common
} // namespace moonray
