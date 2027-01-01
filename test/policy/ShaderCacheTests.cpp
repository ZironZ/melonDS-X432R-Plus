// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "Platform.h"
#include "ShaderCache.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>

namespace
{
namespace fs = std::filesystem;
using namespace melonDS;
using namespace melonDS::ShaderCache;
constexpr Backend GL = Backend::OpenGL;
constexpr Backend VK = Backend::Vulkan;
fs::path Root;

struct Fixture
{
    Fixture()
    {
        Root = fs::temp_directory_path() / ("melonds-shader-test-" + std::to_string(std::random_device{}()));
        if (!fs::create_directory(Root)) throw std::runtime_error("shader test folder");
    }
    ~Fixture()
    {
        std::error_code ec;
        fs::remove_all(Root, ec);
        Root.clear();
    }
};
}

// The policy target has no Qt frontend. Supply isolated equivalents for
// the only two platform services used by the on-disk cache.
namespace melonDS::Platform
{
std::string GetLocalFilePath(const std::string& name)
{
    return (Root / name).u8string();
}

bool WriteLocalFileAtomically(const std::string& name, const void* bytes, size_t size)
{
    const auto path = Root / name;
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream file(path, std::ios::binary);
    file.write(static_cast<const char*>(bytes), size);
    file.close();
    return !file.fail();
}
}

POLICY_TEST(ShaderCacheSeparateNamespacesIntegrityAndLegacySlots)
{
    Fixture f;
    constexpr Key id{10, 12};
    const std::vector<u8> data{1, 2, 3, 4, 5};
    Write(GL, id, data.data(), data.size());
    CHECK(Read(GL, id) == data);
    CHECK(Read(VK, id).empty());
    Write(VK, id, data.data(), data.size());
    const auto vk = Root / "vulkan-shader-cache";
    const auto gl = Root / "opengl-shader-cache";
    const auto filename = "000000000000000c000000000000000a.bin";
    fs::rename(vk / filename, vk / "12.bin");
    CHECK(Read(VK, id) == data); // hole in slot 10, match in slot 12
    CHECK(Read(VK, {12, 99}).empty()); // collision is not a hit
    const auto path = gl / filename;
    std::ofstream(path, std::ios::binary | std::ios::app).put('X');
    CHECK(Read(GL, id).empty());
    fs::resize_file(path, 2);
    CHECK(Read(GL, id).empty());
    Write(GL, id, data.data(), data.size());
    Write(GL, id, data.data(), MaxEntryBytes + 1);
    CHECK(Read(GL, id) == data);
}

POLICY_TEST(VulkanPipelineStorageIsIndependentAndChecksIntegrity)
{
    Fixture f;
    constexpr Backend pipelines = Backend::VulkanPipeline;
    constexpr Key id{10, 12};
    const std::vector<u8> shader{1, 2, 3}, data{4, 5, 6, 7};
    Write(VK, id, shader.data(), shader.size());
    CHECK(Read(pipelines, id).empty());
    Write(pipelines, id, data.data(), data.size());
    CHECK(Read(pipelines, id) == data);
    CHECK(Read(VK, id) == shader);
    const auto dir = Root / "vulkan-pipeline-cache";
    const auto file = dir / "000000000000000c000000000000000a.bin";
    fs::rename(file, dir / "10.bin");
    CHECK(Read(pipelines, id).empty()); // Only SPIR-V uses legacy slots.
    fs::rename(dir / "10.bin", file);
    std::fstream(file, std::ios::in | std::ios::out | std::ios::binary).seekp(-1, std::ios::end).put('x');
    CHECK(Read(pipelines, id).empty());
    fs::resize_file(file, 2);
    CHECK(Read(pipelines, id).empty());
    Write(pipelines, id, data.data(), data.size());
    CHECK(Read(pipelines, id) == data);
    fs::resize_file(file, MaxEntryBytes + 100);
    CHECK(Read(pipelines, id).empty());
    CHECK(Read(VK, id) == shader);
}

POLICY_TEST(ShaderCacheReclaimsLeastRecentFilesWithoutTouchingOtherData)
{
    Fixture f;
    const auto dir = Root / "opengl-shader-cache";
    const std::vector<u8> data{1, 2, 3};
    Write(GL, {1, 0}, data.data(), data.size());
    const auto hot = dir / "00000000000000000000000000000001.bin";
    const auto old = dir / "00000000000000000000000000000002.bin";
    const auto unrelated = dir / "do-not-evict.bin";
    std::ofstream(unrelated).put('x');
    fs::last_write_time(hot, fs::file_time_type::clock::now() - std::chrono::hours(24));
    Write(GL, {2, 0}, data.data(), data.size());
    fs::last_write_time(old, fs::file_time_type::clock::now() - std::chrono::hours(12));
    for (size_t i = 3; i <= MaxFiles; ++i)
        Write(GL, {i, 0}, data.data(), data.size());
    CHECK(Read(GL, {1, 0}) == data);
    Write(GL, {MaxFiles+1, 0}, data.data(), data.size());
    CHECK(fs::exists(hot));
    CHECK(!fs::exists(old));
    CHECK(fs::exists(unrelated));
    CHECK(Read(GL, {MaxFiles+1, 0}) == data);
    CHECK(std::distance(fs::directory_iterator(dir), fs::directory_iterator{}) <= MaxFiles + 1);
}

POLICY_TEST(ShaderCacheBlockedPathIsANonfatalMiss)
{
    Fixture f;
    const auto dir = Root / "opengl-shader-cache";
    std::ofstream(dir).put('x');
    const u8 data = 3;
    Write(GL, {1, 0}, &data, 1);
    CHECK(Read(GL, {1, 0}).empty());
    CHECK(fs::file_size(dir) == 1);
    Write(VK, {1, 0}, &data, 1);
    CHECK_EQ(Read(VK, {1, 0}).size(), 1u);
}

POLICY_TEST(ShaderCachePrunesOversizeDirectoryOnOpen)
{
    Fixture f;
    const auto dir = Root / "vulkan-shader-cache";
    fs::create_directory(dir);
    const auto file = dir / "00000000000000000000000000000002.bin";
    std::ofstream(file).put('x');
    fs::resize_file(file, MaxBytes + 1);
    CHECK(Read(VK, {2, 0}).empty());
    CHECK(!fs::exists(file));
}
