// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"
#include <functional>
#include <string>

namespace melonDS
{
// Source/material policy and the full crop rectangle are independent identity
// fields. Do not truncate bounds to fit the already packed resource-policy word.
struct VulkanTextureCacheKey
{
    u64 Resource=0,Bounds=0;
    std::string Palette;
    std::string Texels; // Populated only for small native indexed images.
    bool operator==(const VulkanTextureCacheKey& other)const
    { return Resource==other.Resource&&Bounds==other.Bounds&&Palette==other.Palette&&Texels==other.Texels; }
};
struct VulkanTextureCacheKeyHash
{
    size_t operator()(const VulkanTextureCacheKey& key)const
    {
        auto source=std::hash<u64>{}(key.Resource);
        if (!key.Palette.empty()) source ^= std::hash<std::string>{}(key.Palette);
        if (!key.Texels.empty()) source ^= std::hash<std::string>{}(key.Texels)+0x9e3779b9u+(source<<6)+(source>>2);
        return key.Bounds?source^(std::hash<u64>{}(key.Bounds)+0x9e3779b97f4a7c15ull+(source<<6)+(source>>2)):source;
    }
};
}
