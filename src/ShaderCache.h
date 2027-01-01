// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "types.h"
#include <cstddef>
#include <vector>

namespace melonDS::ShaderCache
{
enum class Backend { OpenGL, Vulkan, VulkanPipeline };

// Preserve the existing Vulkan on-disk key layout.
struct Key
{
    u64 Low, High;
};

constexpr size_t MaxEntryBytes = 16 * 1024 * 1024;
constexpr size_t MaxBytes = 64 * 1024 * 1024; // per backend, including headers
constexpr size_t MaxFiles = 1024;

bool Available();
// A missing, corrupt or incompatible entry is always a source compile.
std::vector<u8> Read(Backend backend, Key key);
void Write(Backend backend, Key key, const void* data, size_t size);
}
