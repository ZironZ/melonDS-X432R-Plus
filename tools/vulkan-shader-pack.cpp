// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanShaderPrograms.h"
#include "VulkanCuNNyShaders.h"
#include "VulkanArtCNNShaders.h"
#include "VulkanWideShaderPrograms.h"
#include "VulkanRasterShaderSource.h"
#include "VulkanSSAO.h"
#include "RendererSettings.h"
#include "VulkanScanoutShader.h"
#include "VulkanWindowShaders.h"
#define XXH_INLINE_ALL
#include "xxhash/xxhash.h"
#include <shaderc/shaderc.hpp>
#include <cstdint>
#include <cstdio>
#include <cstring>
#ifdef MELONDS_PACK_ZSTD
#include <zstd.h>
#endif
#include <fstream>
#include <map>
#include <stdexcept>
#include <vector>

int main(int argc, char** argv)
{
    if (argc != 2) return 1;
    shaderc::Compiler compiler;
    shaderc::CompileOptions options;
    options.SetTargetEnvironment(shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_1);
    options.SetTargetSpirv(shaderc_spirv_version_1_3);
    options.SetOptimizationLevel(shaderc_optimization_level_performance);
    using Key = std::pair<uint64_t, uint64_t>;
    std::map<Key, std::vector<uint32_t>> modules;
    auto compile = [&](const char* name, const std::string& source, shaderc_shader_kind kind = shaderc_compute_shader) {
        // Match FindBuiltinShader. Identical GLSL can target different execution models.
        const auto hash = XXH3_128bits_withSeed(source.data(), source.size(), kind);
        Key key{hash.high64, hash.low64};
        if (modules.count(key)) return;
        auto result = compiler.CompileGlslToSpv(source, kind, name, options);
        if (result.GetCompilationStatus() != shaderc_compilation_status_success)
            throw std::runtime_error(result.GetErrorMessage());
        modules[key].assign(result.cbegin(), result.cend());
    };
    compile("Window vertex", melonDS::Vulkan::WindowShaders::Vertex, shaderc_vertex_shader);
    compile("Window fragment", melonDS::Vulkan::WindowShaders::Fragment(), shaderc_fragment_shader);

    // ArtCNN warmup uses the same FP32 stages for every scale through pass 9.
    // Pass 10 either writes the final 2x pixels or feeds a scale-specific
    // spline pass. Leave that spline and optional FP16 arithmetic to runtime.
    auto artCNN = [&](bool artwork, bool textureRGBA8) {
        using melonDS::VulkanArtCNNShaders::Pass;
        for (bool denoise : {false, true})
            for (unsigned pass = 0; pass <= 9; ++pass)
                compile("ArtCNN", Pass(pass, 2, denoise, artwork, false, textureRGBA8));
        compile("ArtCNN2x", Pass(10, 2, false, artwork, false, textureRGBA8));
        compile("ArtCNNIntermediate", Pass(10, 3, false, artwork, false, textureRGBA8));
    };
    artCNN(false, false); // screens
    artCNN(true, false);  // 2D artwork
    artCNN(true, true);   // RGBA8 textures
    compile("ArtCNN2xPreserveAlpha", melonDS::VulkanArtCNNShaders::Pass(10, 2, false, true, true));

    // Artwork extent is a push constant. Only the final pass depends on scale.
    // Optional FP16 variants compile into the user's shader cache during warmup.
    for (unsigned pass = 0; pass <= 6; ++pass)
        compile("CuNNyArtwork", melonDS::VulkanCuNNyShaders::Pass(pass, 2, 1, 1, true, false));
    compile("CuNNyArtwork4x", melonDS::VulkanCuNNyShaders::Pass(6, 4, 1, 1, true, false));

    using namespace melonDS::VulkanShaders;
    compile("CaptureCrossfade", CaptureCrossfadeBlend());
    compile("ScanoutArtworkPatch", ScanoutArtworkPatch());
    for (int scale = 2; scale <= melonDS::RendererSettings::MaxVulkanRasterScale; ++scale)
        for (bool expand : {false, true})
            compile("PostprocessingMasterBrightness", PostprocessingMasterBrightness(scale, expand));
    compile("CutsceneComposite", CutsceneComposite());
    compile("Native3DResolve", Native3DResolve());
    compile("TextureAlphaAwareMips", TextureAlphaAwareMips());
    for (bool splineRGB : {false, true})
        compile("TextureModelAlphaRepack", TextureModelAlphaRepack(splineRGB));
    compile("NativeLayerUpscale", NativeLayerUpscale(false, true));
    compile("ScanoutCaptureOverlay", melonDS::ScanoutCaptureOverlayShader());
    compile("ScanoutCaptureEndpoints", melonDS::ScanoutCaptureEndpointsShader());
    for (bool a : {false, true})
    {
        compile("NNEDI3", NeuralPass(a));
        compile("NativeLayerUpscale", NativeLayerUpscale(a));
        compile("NativeLayerModel", NativeLayerModel(a));
        compile("ScanoutLayerResolve", NativeLayerResolve(a));
        compile("ScanoutHybrid", Hybrid(a,false,false));
        if (a)
        {
            compile("ScanoutHybrid", Hybrid(true,false,true));
            compile("ScanoutHybridLegacy", Hybrid(true,true,false));
            compile("ScanoutHybridLegacy", Hybrid(true,true,true));
        }
        if (a)
        {
            using melonDS::VulkanScanoutProgram;
            for (auto program : {VulkanScanoutProgram::Enhanced,VulkanScanoutProgram::Spline36,VulkanScanoutProgram::CachedArtwork,
                                 VulkanScanoutProgram::CachedArtworkNoText})
            {
                compile("ScanoutEnhanced", melonDS::ScanoutShader(program));
                if (program!=VulkanScanoutProgram::Spline36)
                    compile("ScanoutEnhancedNativeLCD", melonDS::ScanoutShader(program,true));
                if (melonDS::IsCachedScanout(program))
                    for (bool nativeLCD : {false,true})
                        compile("ScanoutArtworkSupersample", melonDS::ScanoutShader(program,nativeLCD,true));
            }
        }
        else compile("ScanoutNative", melonDS::ScanoutShader());
        for (bool b : {false, true})
        {
            compile("ExpandedScene", WidePresentation(a,b));
            if (a || b) compile("WideCapture", WideCapture(a,b));
            compile("ArtworkPadding", ArtworkPadding(a,b));
            compile("ArtworkMask", ArtworkMask(a,b));
        }
    }
    compile("BGFullMapCopy", BGFullMapCopy(false));
    compile("BGFullMapCopy", BGFullMapCopy(true));
    compile("ScanoutOrdinaryOBJ", melonDS::ScanoutOrdinaryOBJShader());
    compile("NNEDI3Resolve", NeuralResolve());
    compile("NNEDI3ScreenResolve", NeuralScreenResolve());
    compile("FinalSpline36", FinalSpline36());
    using namespace melonDS::VulkanRendererShaders;
    // Tile widths reflect actual workgroup geometry. All output resolutions
    // within each geometry share these modules.
    for (int tile : {8, 16, 32})
    {
        auto raster = [&](const std::string& body, std::vector<const char*> defines,
                          bool wide=false, bool filtered=false, bool inset=false, bool capture=false) {
            compile(defines.front(), melonDS::RasterShaderSource(body, defines, tile, wide, filtered, inset, capture));
        };
        raster(BinCombined,{"BinCombined"});
        raster(ClearCoarseBinMask,{"ClearCoarseBinMask"});
        raster(ClearIndirectWorkCount,{"ClearIndirectWorkCount"});
        raster(CalcOffsets,{"CalculateWorkOffsets"});
        raster(SortWork,{"SortWork"});
        for (bool wide : {false,true})
        {
            for (unsigned mask=0; mask<8; ++mask)
            {
                std::vector<const char*> defs{"FinalPass"};
                if (mask & 4) defs.push_back("AntiAliasing");
                if (mask & 1) defs.push_back("EdgeMarking");
                if (mask & 2) defs.push_back("Fog");
                raster(FinalPass,defs,wide);
                raster(SSAOFinalPass(),defs,wide);
            }
            for (auto depth : {"ZBuffer","WBuffer"})
            {
                raster(InterpSpans,{"InterpSpans",depth});
                raster(DepthBlend,{"DepthBlend",depth},wide);
                raster(SSAODepthBlend(),{"DepthBlend",depth},wide);
                raster(Rasterise,{"Rasterise",depth,"ShadowMask"},wide);
                raster(Rasterise,{"Rasterise",depth,"NoTexture"},wide);
                for (auto mode : {"Toon","Highlight"})
                    raster(Rasterise,{"Rasterise",depth,"NoTexture",mode},wide);
                for (auto mode : {"Decal","Modulate","Toon","Highlight"})
                {
                    std::vector<const char*> defs{"Rasterise",depth,"UseTexture",mode};
                    for (bool filtered : {false,true})
                        for (bool inset : {false,true}) raster(Rasterise,defs,wide,filtered,inset);
                    raster(Rasterise,defs,wide,false,false,true);
                }
            }
        }
    }
    std::ofstream file(argv[1]);
    if (!file) return 1;
    struct Slice {size_t Offset, Bytes, Words;};
    std::map<std::vector<uint32_t>,Slice> unique;
    std::map<Key,Slice> index;
    size_t offset = 0;
    file << "static constexpr u8 BuiltinBytes[] = {\n" << std::hex;
    for (auto& [key, words] : modules)
    {
        auto [it, inserted] = unique.try_emplace(words);
        if (inserted)
        {
            const size_t size = words.size()*sizeof(uint32_t);
#ifdef MELONDS_PACK_ZSTD
            std::vector<uint8_t> bytes(ZSTD_compressBound(size));
            const size_t count = ZSTD_compress(bytes.data(),bytes.size(),words.data(),size,3);
            if (ZSTD_isError(count)) throw std::runtime_error(ZSTD_getErrorName(count));
            bytes.resize(count);
#else
            std::vector<uint8_t> bytes(size);
            std::memcpy(bytes.data(),words.data(),size);
#endif
            it->second = {offset,bytes.size(),words.size()};
            offset += bytes.size();
            for (size_t i=0;i<bytes.size();++i)
                file << "0x" << unsigned(bytes[i]) << ',' << (i%24==23 ? "\n" : "");
            file << '\n';
        }
        index.emplace(key,it->second);
    }
    file << "};\nstatic constexpr BuiltinShader BuiltinShaders[] = {\n";
    for (auto& [key, slice] : index)
        file << "{0x" << key.first << "ull,0x" << key.second << "ull,0x" << slice.Offset
             << "u,0x" << slice.Bytes << "u,0x" << slice.Words << "u},\n";
    file << "};\n";
    file.close();
    return file.fail() ? 1 : 0;
}
