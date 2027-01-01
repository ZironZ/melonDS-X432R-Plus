// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <iterator>
#include "GPU3D.h"
#include "GPU3D_ComputeGeometry.h"

namespace melonDS
{
// One std430 vec4 per polygon. The DS interpolator still decides visibility.
struct SSAODepthPlane
{
    float Dx, Dy, Constant, Valid;
};
static_assert(sizeof(SSAODepthPlane) == 16);

// Projected Z and reciprocal W are affine in screen coordinates. Fit all
// projected vertices together so clipped faces share a single smooth slope.
inline SSAODepthPlane FitSSAODepthPlane(const Polygon& polygon, int scale, bool hires,
                                        int width = 256, int height = 192)
{
    const u32 count = polygon.NumVertices;
    if (count < 3 || count > std::size(polygon.Vertices))
        return {};

    // The native compute raster uses integer DS positions even when the
    // user enables high-precision coordinates for higher resolutions.
    hires = hires && scale > 1;
    double x = 0, y = 0, z = 0;
    double xx = 0, xy = 0, yy = 0, xz = 0, yz = 0;
    for (u32 i = 0; i < count; ++i)
    {
        const auto& vertex = *polygon.Vertices[i];
        // Retain subpixel precision through the view transform. Expanded X
        // can have a denominator of 16 * 256. Round only for integer vertices.
        constexpr int precision = 16 * 256;
        const auto pos = ScaleComputeViewPosition(vertex, hires ? precision : 1, hires, width, height);
        const double factor = hires ? double(scale) / precision : scale;
        const double px = pos[0] * factor;
        const double py = pos[1] * factor;
        if (polygon.WBuffer && polygon.FinalZ[i] <= 0)
            return {};
        const double pz = polygon.WBuffer ? 1.0 / polygon.FinalZ[i] : polygon.FinalZ[i];
        x += px;
        y += py;
        z += pz;
        xx += px * px;
        xy += px * py;
        yy += py * py;
        xz += px * pz;
        yz += py * pz;
    }

    // Center the least-squares equations at the polygon centroid.
    x /= count;
    y /= count;
    z /= count;
    xx -= count * x * x;
    xy -= count * x * y;
    yy -= count * y * y;
    xz -= count * x * z;
    yz -= count * y * z;
    const double det = xx * yy - xy * xy;
    if (det <= 1e-9)
        return {}; // Lines and points retain their rasterized depth.

    const double dx = (xz * yy - yz * xy) / det;
    const double dy = (yz * xx - xz * xy) / det;
    return {float(dx), float(dy), float(z - dx * x - dy * y), 1.0f};
}
}
