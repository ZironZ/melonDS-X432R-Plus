// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "VulkanSupport.h"
#include "ShaderCache.h"
#include "xxhash/xxhash.h"

#include <cstring>

namespace melonDS::Vulkan
{
// Pipeline data is opaque to the emulator. The driver's version-one header
// identifies the device, while our disk key also separates driver updates
// and process ABIs. Leave shader changes to Vulkan's per-pipeline lookup.
struct PipelineCacheIdentity
{
    explicit PipelineCacheIdentity(const VkPhysicalDeviceProperties& properties)
        : Header{sizeof(Header), VK_PIPELINE_CACHE_HEADER_VERSION_ONE,
                 properties.vendorID, properties.deviceID, {}},
          DriverVersion(properties.driverVersion)
    {
        std::memcpy(Header.pipelineCacheUUID, properties.pipelineCacheUUID, VK_UUID_SIZE);
    }

    ShaderCache::Key Key() const
    {
        static_assert(sizeof(Header) == 32);
        const u64 seed = (u64(DriverVersion) << 32) | (sizeof(void*) << 8) | 1u;
        const auto hash = XXH3_128bits_withSeed(&Header, sizeof(Header), seed);
        return {hash.low64, hash.high64};
    }

    bool Accepts(const std::vector<u8>& data) const
    {
        return data.size() > sizeof(Header) && data.size() <= ShaderCache::MaxEntryBytes &&
               std::memcmp(data.data(), &Header, sizeof(Header)) == 0;
    }

private:
    VkPipelineCacheHeaderVersionOne Header;
    u32 DriverVersion;
};
}
