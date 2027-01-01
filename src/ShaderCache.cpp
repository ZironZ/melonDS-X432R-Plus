// SPDX-License-Identifier: GPL-3.0-or-later
#include "ShaderCache.h"
#include "Platform.h"
#include "xxhash/xxhash.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>

namespace melonDS::ShaderCache
{
namespace
{
namespace fs = std::filesystem;
struct Header
{
    Key Source;
    u64 CodeHash;
};
static_assert(sizeof(Header) == 24);

fs::path CacheRoot()
{
    auto root = fs::u8path(Platform::GetLocalFilePath(""));
    // Before frontend path initialization the local path may just be "/".
    if (!root.is_absolute() || !root.has_relative_path()) return {};
    return root;
}

struct Cache
{
    std::mutex Mutex;
    fs::path Directory;
    uintmax_t Bytes = 0;
    size_t Count = 0;

    // Only collect files named by this cache. Ignore temporary files, links,
    // unrelated data and any other directories under the emulator root.
    static bool Owns(const fs::path& path, Backend backend)
    {
        const auto name = path.filename().u8string();
        if (name.size() <= 4 || name.compare(name.size()-4, 4, ".bin") != 0) return false;
        const auto stem = name.substr(0, name.size()-4);
        if (stem.size() == 32) return stem.find_first_not_of("0123456789abcdef") == std::string::npos;
        return backend == Backend::Vulkan && stem.size() <= 4 &&
            (stem.size() == 1 || stem[0] != '0') && (stem.size() < 4 || stem <= "1023") &&
            stem.find_first_not_of("0123456789") == std::string::npos;
    }

    void Trim(Backend backend)
    {
        struct File { fs::path Path; fs::file_time_type Time; uintmax_t Size; };
        std::vector<File> files;
        Bytes = Count = 0;
        std::error_code ec;
        for (fs::directory_iterator it(Directory, ec), end; !ec && it != end; it.increment(ec))
        {
            const auto& entry = *it;
            std::error_code error;
            if (!fs::is_regular_file(entry.symlink_status(error)) || !Owns(entry.path(), backend)) continue;
            const auto size = entry.file_size(error);
            if (error) continue;
            const auto time = entry.last_write_time(error);
            if (error) continue;
            files.push_back({entry.path(), time, size});
            Bytes += size;
            ++Count;
        }
        if (Bytes <= MaxBytes && Count <= MaxFiles) return;
        std::sort(files.begin(), files.end(), [](const File& a, const File& b) {
            return a.Time < b.Time;
        });
        // Clear a little headroom so a batch of new shaders need not rescan
        // the directory for each write at the limit.
        for (const auto& file : files)
        {
            if (Bytes <= MaxBytes * 9 / 10 && Count <= MaxFiles * 9 / 10) break;
            if (fs::remove(file.Path, ec))
            {
                Bytes -= file.Size;
                --Count;
            }
        }
    }

    bool Prepare(Backend backend)
    {
        const auto root = CacheRoot();
        if (root.empty()) return false;
        const auto dirName = backend == Backend::VulkanPipeline ? "vulkan-pipeline-cache" :
                             backend == Backend::Vulkan ? "vulkan-shader-cache" : "opengl-shader-cache";
        auto dir = root / dirName;
        std::error_code ec;
        const auto status = fs::symlink_status(dir, ec);
        if (status.type() != fs::file_type::not_found && !fs::is_directory(status)) return false;
        if (Directory != dir)
        {
            Directory = std::move(dir);
            Trim(backend);
        }
        return true;
    }

    std::vector<u8> Load(const fs::path& path, Key key)
    {
        std::error_code ec;
        if (!fs::is_regular_file(fs::symlink_status(path, ec))) return {};
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file) return {};
        const std::streamoff size = file.tellg();
        if (size <= std::streamoff(sizeof(Header)) ||
            size > std::streamoff(sizeof(Header) + MaxEntryBytes)) return {};
        Header header;
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(&header), sizeof(header)) ||
            header.Source.Low != key.Low || header.Source.High != key.High) return {};
        std::vector<u8> bytes(size - sizeof(header));
        if (!file.read(reinterpret_cast<char*>(bytes.data()), bytes.size()) ||
            XXH3_64bits(bytes.data(), bytes.size()) != header.CodeHash) return {};
        file.close();
        fs::last_write_time(path, fs::file_time_type::clock::now(), ec);
        return bytes;
    }
};

Cache& For(Backend backend)
{
    static Cache gl, vk, pipelines;
    if (backend == Backend::VulkanPipeline) return pipelines;
    return backend == Backend::OpenGL ? gl : vk;
}

std::string Filename(Key key)
{
    char name[37];
    std::snprintf(name, sizeof(name), "%016llx%016llx.bin",
        static_cast<unsigned long long>(key.High), static_cast<unsigned long long>(key.Low));
    return name;
}
}

bool Available()
{
    return !CacheRoot().empty();
}

std::vector<u8> Read(Backend backend, Key key)
{
    auto& cache = For(backend);
    std::lock_guard lock(cache.Mutex);
    if (!cache.Prepare(backend)) return {};
    auto bytes = cache.Load(cache.Directory / Filename(key), key);
    if (!bytes.empty() || backend != Backend::Vulkan) return bytes;
    // Preserve the old bounded-slot Vulkan cache, including holes in a chain.
    u64 slot = key.Low;
    for (unsigned probe = 0; probe < 8; ++probe)
    {
        bytes = cache.Load(cache.Directory / (std::to_string(slot % 1024) + ".bin"), key);
        if (!bytes.empty()) break;
        slot = probe == 0 ? key.High : slot + ((key.High >> 32) | 1);
    }
    return bytes;
}

void Write(Backend backend, Key key, const void* data, size_t size)
{
    if (!data || !size || size > MaxEntryBytes) return;
    auto& cache = For(backend);
    std::lock_guard lock(cache.Mutex);
    if (!cache.Prepare(backend)) return;
    // QSaveFile can follow a destination symlink. Never write through one.
    const auto filename = Filename(key);
    std::error_code ec;
    const auto status = fs::symlink_status(cache.Directory / filename, ec);
    if (status.type() != fs::file_type::not_found && !fs::is_regular_file(status)) return;
    const Header header{key, XXH3_64bits(data, size)};
    std::vector<u8> entry(sizeof(header) + size);
    std::memcpy(entry.data(), &header, sizeof(header));
    std::memcpy(entry.data()+sizeof(header), data, size);
    const auto name = cache.Directory.filename().u8string() + "/" + filename;
    if (!Platform::WriteLocalFileAtomically(name, entry.data(), entry.size())) return;
    // Overwrites can only overestimate usage. Recount at the threshold.
    cache.Bytes += entry.size();
    ++cache.Count;
    if (cache.Bytes > MaxBytes || cache.Count > MaxFiles) cache.Trim(backend);
}
}
