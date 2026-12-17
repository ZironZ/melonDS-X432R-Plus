// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
namespace melonDS {
inline constexpr const char* VulkanScanoutLayerRows = R"(
struct LayerRow { uint enhancedMask, priorities, blend, factors; };
const uint LiveAffineOBJ = 1u << 17u;
const uint HybridCleanLegacyCandidate = 1u << 28u;
)";
}
