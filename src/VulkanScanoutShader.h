// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "AffineScanlinePresentation.h"

#include "LayerCompositionShader.h"
#include "DisplayCaptureLayout.h"
#include "BGSourceShader.h"
#include "BGSourceFilteringShader.h"
#include "VulkanScanoutOBJShader.h"
#include "ResolvedOBJShader.h"
#include "OBJSourceSamplingShader.h"
#include "PixelCenterSamplingShader.h"
#include "VulkanColorShader.h"
#include "VulkanNativeLayerColorShader.h"
#include "VulkanScanoutEffects.h"
#include "VulkanShaderPrograms.h"
#include "VulkanOrdinaryLayerShader.h"

namespace melonDS
{
namespace VulkanScanoutLayout
{
constexpr u32 Width = 256, Height = 192, Area = Width*Height;
constexpr u32 LCDWords = 4*Area;
constexpr u32 CaptureBytes = 4*DisplayCaptureLayout::BankBytes;
constexpr u32 FinalInputWords = LCDWords+CaptureBytes/sizeof(u32);
constexpr u32 FinalControlWords = FinalInputWords+LCDWords;
constexpr u32 FinalControlBytes = 2*Height*4*sizeof(u32);
constexpr u32 HybridRowsWords = FinalControlWords+FinalControlBytes/sizeof(u32);
constexpr u32 HybridMetadataWords = HybridRowsWords+2*Height*4;
constexpr u32 HybridBlackWords = HybridMetadataWords+2*Area*3;
constexpr u32 HybridWhiteWords = HybridBlackWords+2*Area;
constexpr u32 MovieMaskWords = HybridWhiteWords+2*Area;
constexpr u32 NativeForegroundWords = MovieMaskWords+2*Area;
constexpr u32 NativeCapturePrecisionWords = NativeForegroundWords+2*Area;
constexpr u32 FilteredCaptureInputWords = NativeCapturePrecisionWords+CaptureBytes/sizeof(u16);
constexpr u32 OrdinaryLayerWords = FilteredCaptureInputWords+Area;
constexpr u32 OrdinaryWindowWords = OrdinaryLayerWords+6*Area*3;
constexpr u32 ResolvedCaptureWords = OrdinaryWindowWords+3*Area;
constexpr u32 LiveBlackWords = ResolvedCaptureWords+4*Area;
constexpr u32 LiveWhiteWords = LiveBlackWords+Area;
// Keep regular probes and capture companions intact until all rows qualify.
constexpr u32 PaneBlackWords = LiveWhiteWords+Area;
constexpr u32 PaneWhiteWords = PaneBlackWords+Area;
constexpr u32 PaneInputWords = PaneWhiteWords+Area;
constexpr u32 PaneMetadataWords = PaneInputWords+2*Area;
constexpr u32 NativeOutputBytes = (PaneMetadataWords+6*Area)*sizeof(u32);
constexpr u32 LiveEndpointRecording = 1u<<6;
constexpr u32 LiveAffineOBJ = 1u<<17;
constexpr u32 OrdinaryLayerRecording = 1u<<3;
constexpr u32 BitmapStackRecording = 1u<<4;
constexpr u32 PrecisionCaptureEnabled = 16u;
constexpr u32 ResolvedCaptureWrite = 32u;
constexpr u32 ResolvedCaptureBankShift = 8;
constexpr u32 CaptureEndpoints = 1u<<16;
constexpr u32 CaptureTileForeground = 1u<<3;
constexpr u32 CaptureEndpointsControl = 1u<<4;
constexpr u32 CapturedBitmapOverlay = 1u<<29;
constexpr u32 CapturedBitmapLayerShift = 8;
constexpr u32 CapturedBitmapHalvesShift = 10;
constexpr u32 CapturedOBJOverlay = 1u<<26;
constexpr u32 CapturedOBJOverlayControl = 1u<<2;
constexpr u32 CaptureOverlayEngineB = 1u<<3;
constexpr u32 CaptureOverlayRecording = 1u<<5;
// WinMask bits 0..5 are the two rectangular latches.
constexpr u32 FilterOBJWindow = 1u<<6;
constexpr u32 AffineArtworkCoverage = 1u<<27;
constexpr u32 ForegroundPaneMask = 1u<<31; // Engine stack option, not a BG artwork offset
constexpr u32 WindowedAffineFilterInput = 1u<<1; // FinalInput bit; native upload only
constexpr u32 AffineArtworkSupersample = 1u<<25;
constexpr u32 MaskedEdgeArtwork = 1u<<24;
constexpr u32 MaskedEdgeBackground = 1u<<23;
constexpr u32 MaskedEdgeSprite = 1u<<14;
constexpr u32 HybridBitmapStack = 1u<<15;
constexpr u32 OrderedCoverage = 1u<<2;
constexpr u32 FractionalBackgroundShift = 4; // One bit per BG, including text BG0 and BG1.
constexpr u32 FractionalTextBackground = 1u<<18;
constexpr u32 OpaqueBackgroundUnderlay = 1u<<31; // BG artwork offset flag
constexpr u32 CenteredBackgrounds = 1u<<19;
constexpr u32 CenteredSprites = 1u<<20;
constexpr u32 PrecisionCompanionOBJ = 1u<<21;
constexpr u32 FilteredCaptureSource = 1u<<22;
constexpr u32 DiagnosticModeShift = 12;
constexpr u32 NestedArtworkMember = 1u<<6;
constexpr u32 NestedArtworkRoot = 1u<<7;
}

inline std::string ScanoutCaptureOverlayShader()
{
    return std::string("#version 450\nconst uint CapturedOBJOverlayControl=")+
        std::to_string(VulkanScanoutLayout::CapturedOBJOverlayControl)+
        "u, CaptureEndpointsControl="+std::to_string(VulkanScanoutLayout::CaptureEndpointsControl)+
        "u, CaptureOverlayEngineB="+
        std::to_string(VulkanScanoutLayout::CaptureOverlayEngineB)+"u;\n"+VulkanColorShader+
        VulkanShaders::CaptureSpritePresentation()+R"(
layout(local_size_x=8,local_size_y=8) in;
layout(constant_id=0) const uint Scale=2u;
layout(std430,binding=0) readonly buffer Video { uint pixels[]; } retained;
layout(std430,binding=1) readonly buffer UI { uint pixels[]; } artwork;
layout(std430,binding=2) readonly buffer Control { uvec4 rows[]; } controls;
layout(std430,binding=3) writeonly buffer Output { uint pixels[]; } outputData;
layout(push_constant) uniform Params { uint screens,engines; } cmd;
void main()
{
    uvec3 p=gl_GlobalInvocationID;
    if (cmd.screens==2u) ++p.z;
    uvec4 row=controls.rows[p.z*192u+p.y/Scale];
    if ((row.w&CaptureEndpointsControl)!=0u || (row.w&(1u<<(p.x/(128u*Scale))))==0u) return;
    uint engine=(row.w&CaptureOverlayEngineB)!=0u ? 1u : 0u;
    // Engine mask zero selects the clean raster and current UI endpoints.
    if (cmd.engines==0u) {
        uint span=49152u*Scale*Scale, local=p.y*256u*Scale+p.x;
        uint n=p.y/Scale*256u+p.x/Scale;
        uint raw=retained.pixels[(n*Scale+p.y%Scale)*Scale+p.x%Scale];
        vec4 direct=DirectRasterColor(raw);
        vec3 b=unpackUnorm4x8(artwork.pixels[local]).bgr;
        vec3 w=unpackUnorm4x8(artwork.pixels[span+local]).bgr;
        vec3 gain=max(w-b,vec3(0));
        vec3 color=direct.rgb*direct.a;
        if (!PresentationEndpointLooksPassThrough(b,gain))
            color=b+gain*color;
        uint rgb=(packUnorm4x8(vec4(color,1.0))>>2u)&0x003f3f3fu;
        outputData.pixels[p.z*span+local]=brightnessBGRA(rgb,row.y);
        return;
    }
    if ((cmd.engines&(1u<<engine))==0u) return;
    uint index=((p.z*192u*Scale+p.y)*256u*Scale)+p.x;
    vec4 base=unpackUnorm4x8(retained.pixels[index]).bgra;
    vec4 ui=unpackUnorm4x8(artwork.pixels[((engine*192u*Scale+p.y)*256u*Scale)+p.x]);
    vec3 resolved=(row.w&CapturedOBJOverlayControl)!=0u ? mix(ui.rgb,base.rgb,base.a) : mix(base.rgb,ui.rgb,ui.a);
    uvec3 rgb=uvec3(resolved*255.0+0.5)>>2u;
    outputData.pixels[index]=brightnessBGRA(packed(rgb,RGB6Shift),row.y);
}
)";
}

// Same two-plane filter workspace as live 3D. The second plane is
// white minus black, evaluated before saturation so additive UI retains
// the full slope even when a white probe would clip.
inline std::string ScanoutCaptureEndpointsShader()
{
    return std::string("#version 450\nconst uint CaptureEndpointsControl=")+
        std::to_string(VulkanScanoutLayout::CaptureEndpointsControl)+"u;\n"+VulkanColorShader+R"(
layout(local_size_x=8,local_size_y=8) in;
layout(constant_id=0) const uint Scale=2u;
layout(std430,binding=0) readonly buffer Underlay { uint pixels[]; } retained;
layout(std430,binding=1) readonly buffer Filtered { uint pixels[]; } endpoints;
layout(std430,binding=2) readonly buffer Control { uvec4 rows[]; } controls;
layout(std430,binding=3) buffer Output { uint pixels[]; } outputData;
layout(std430,binding=4) readonly buffer Exact { uint pixels[]; } exactScene;
layout(std430,binding=5) readonly buffer Native { uint pixels[]; } nativePair;
layout(push_constant) uniform Params { uint screen; uint producer; uint restore; } cmd;
void main()
{
    uvec2 p=gl_GlobalInvocationID.xy;
    uint y=cmd.screen*192u+p.y/Scale;
    uvec4 row=controls.rows[y];
    uint local=p.y*256u*Scale+p.x;
    if (cmd.restore!=0u) {
        // Match direct VRAM display, including changes partway down the LCD.
        uint lcd=endpoints.pixels[local];
        uvec3 rgb=((uvec3(lcd)>>RGB6Shift)&255u).bgr>>2u;
        outputData.pixels[local]=brightnessBGRA(packed(rgb,RGB6Shift),row.y);
        return;
    }
    // Hidden capture producers have no visible bitmap halves. They write
    // only the companion image, never the current direct-display LCD.
    if ((row.w&CaptureEndpointsControl)==0u ||
        (cmd.producer==0u && (row.w&(1u<<(p.x/(128u*Scale))))==0u)) return;
    uint span=49152u*Scale*Scale;
    uint index=cmd.screen*span+local;
    uint n=y*256u+p.x/Scale;
    uint exactPixel=exactScene.pixels[index], source=retained.pixels[index];
    uint black=endpoints.pixels[local], response=endpoints.pixels[span+local];
    uint nativeBlack=nativePair.pixels[n], nativeResponse=nativePair.pixels[98304u+n];
    // Keep exact DS rounding in constant regions and never interpolate a
    // different window's permissions or a mismatched transparent texel.
    uvec3 rgb=((uvec3(exactPixel)>>RGB6Shift)&255u).bgr>>2u;
    uint stride=256u*Scale;
    uint mask=exactPixel>>24u;
    // Filter support extends beyond one row. In particular a physical
    // screen swap can put an unrelated live pair just beyond the seam.
    // Require a real local UI edge and identical window permissions.
    bool edge=false, boundary=false;
    if ((source>>24u)!=0u && (((black^nativeBlack)|(response^nativeResponse))&0xffffffu)!=0u) {
        for (int dy=-1;dy<=1;++dy) {
            int sy=int(p.y/Scale)+dy;
            if (sy<0 || sy>=192) continue;
            if ((controls.rows[int(y)+dy].w&CaptureEndpointsControl)==0u) {
                boundary=true;
                continue;
            }
            for (int dx=-1;dx<=1;++dx) {
                int sx=int(p.x/Scale)+dx;
                if (sx<0 || sx>=256 || (dx==0 && dy==0)) continue;
                int delta=dy*256+dx;
                uint other=exactScene.pixels[int(index)+(dy*int(stride)+dx)*int(Scale)];
                uint neighbor=other>>24u;
                uint changed=(mask^neighbor)&63u;
                // Hidden 3D capture can prove that denied tile layers at
                // both taps are transparent. Never cross an OBJ, BG0 or
                // effects boundary, or a clip that actually hides artwork.
                if (changed!=0u && ((changed&0x31u)!=0u || (mask&neighbor&64u)==0u))
                    boundary=true;
                int i=int(n)+delta;
                edge=edge || nativePair.pixels[i]!=nativeBlack || nativePair.pixels[98304+i]!=nativeResponse;
            }
        }
    }
    if (!boundary && edge) {
        uvec3 b=(uvec3(black)>>RGB6Shift)&255u;
        uvec3 gain=(uvec3(response)>>RGB6Shift)&255u;
        uvec3 bg=(uvec3(source)>>RGB6Shift)&63u;
        rgb=min((b.bgr*63u+gain.bgr*bg+126u)/252u,uvec3(63u));
    }
    uint color=packed(rgb,RGB6Shift)|0xff000000u;
    if (cmd.producer!=0u) {
        // Store pre-master LCD colour. Same-bank blends read one old
        // sample per invocation, independent of the guest source B.
        if (((cmd.producer>>29u)&3u)>=2u && (cmd.producer&0x1f00u)!=0u) {
            uint prev=outputData.pixels[local];
            uint b=packed(((uvec3(prev)>>RGB6Shift)&255u).bgr>>2u,RGB6Shift)|0xff000000u;
            color=blend555(color,b,min(cmd.producer&31u,16u),min((cmd.producer>>8u)&31u,16u));
        }
        outputData.pixels[local]=brightnessBGRA(color,0u);
    } else outputData.pixels[index]=brightnessBGRA(color,row.y);
}
)";
}

inline std::string ScanoutFilteredCaptureShader(u32 firstRow,u32 rowWords,u32 sourceB,u32 enhancedB,u32 feedback)
{
    return "#version 450\nconst uint FirstRow="+std::to_string(firstRow)+
        "u, RowWords="+std::to_string(rowWords)+"u, SourceB="+std::to_string(sourceB)+
        "u, EnhancedB="+std::to_string(enhancedB)+"u, Feedback="+std::to_string(feedback)+"u;\n"+
        VulkanColorShader+R"(
layout(local_size_x=8,local_size_y=8) in;
layout(constant_id=0) const uint Scale=2u;
layout(std430,binding=0) readonly buffer FilteredA { uint pixels[]; } filtered;
layout(std430,binding=1) readonly buffer CapturedB { uint words[]; } source;
layout(std430,binding=2) writeonly buffer Output { uint pixels[]; } outputData;
layout(push_constant) uniform Capture { uint control; } capture;
void main()
{
    uvec2 p=gl_GlobalInvocationID.xy;
    uvec2 native=p/Scale;
    uvec2 phase=p%Scale;
    uint sampleIndex=(native.y*256u+native.x)*Scale*Scale+phase.y*Scale+phase.x;
    uint row=FirstRow+native.y*RowWords;
    uint a=filtered.pixels[p.y*256u*Scale+p.x];
    uvec3 rgb=((uvec3(a)>>uvec3(16,8,0))&255u)>>2u;
    uint b=source.words[row+SourceB+native.x/2u]>>(16u*(native.x&1u));
    b=unpack555(b);
    if ((source.words[row+EnhancedB]&(1u<<(native.x/128u)))!=0u)
        b=source.words[Feedback+49152u*Scale*Scale+sampleIndex];
    uint bank=(capture.control>>16u)&3u;
    uint start=(capture.control>>18u)&3u;
    uint pixel=(start*16384u+native.y*256u+native.x)&65535u;
    uint address=(196608u+bank*65536u+pixel)*Scale*Scale+phase.y*Scale+phase.x;
    outputData.pixels[address]=blend555(packed(rgb,RGB6Shift)|0xff000000u,b,
        min(capture.control&31u,16u),min((capture.control>>8u)&31u,16u));
}
)";
}

inline std::string ScanoutOrdinaryShader(const std::string& constants,bool raster)
{
    std::string source="#version 450\n";
    if (raster) source+="#define SCALED_RASTER\n";
    source+=constants;
    source=WithLayerCompositionRules(source+"// SHARED_LAYER_COMPOSITION_RULES\n");
    return source+VulkanColorShader+VulkanOrdinaryLayerShader+R"(
layout(local_size_x=8,local_size_y=8) in;
layout(constant_id=0) const uint Scale=2u;
layout(std430,binding=0) readonly buffer Reconstructed {uvec4 pixels[];} reconstructed;
layout(std430,binding=1) readonly buffer Native {uint words[];} nativeData;
layout(std430,binding=2) readonly buffer Rows {uint words[];} rows;
layout(std430,binding=3) buffer Scanout {uint pixels[];} outputData;
#ifdef SCALED_RASTER
layout(binding=4) uniform usampler2D raster;
#endif
layout(push_constant) uniform Parameters {uint slot,retain,mixedScreens;} cmd;
void main()
{
    uvec3 p=gl_GlobalInvocationID;
    uvec2 pos=p.xy/Scale,phase=p.xy%Scale;
    uint pixel=pos.y*256u+pos.x;
    uint row=FirstRow+pos.y*RowWords;
    if (rows.words[row+CountY]!=pos.y) return;
    bool capture=p.z==2u;
    uint engineIndex=capture ? 0u : p.z^rows.words[row+MainLCD];
    uint engine=row+FirstEngine+engineIndex*EngineWords;
    if (cmd.mixedScreens!=0u && ((cmd.mixedScreens&(1u<<p.z))==0u ||
        (rows.words[engine+StackOptions]&MixedBitmap)==0u)) return;
    uint control=rows.words[row+CaptureControl];
    uint mode=(control>>29u)&3u;
    if (rows.words[engine+LayerOutput]!=0u) return;
    if (capture) {
        if (cmd.retain==0u || pos.x>=rows.words[row+CaptureWidth] || mode==1u || (control&(1u<<24u))!=0u)
            return;
    } else if (rows.words[engine+DisplayMode]!=1u) return;

    uint index=p.y*256u*Scale+p.x, span=49152u*Scale*Scale;
    uint owners=nativeData.words[OrdinaryWindow+p.z*49152u+pixel];
    uint plane=p.z+((owners&1u)!=0u ? 3u : 0u);
    uvec4 product=reconstructed.pixels[plane*span+index];
    uvec4 meta=(uvec4(product.z)>>uvec4(0,8,16,24))&255u;
    if (cmd.mixedScreens!=0u) {
        if (meta.r!=16u || (owners&8u)!=0u) return;
        uint base=outputData.pixels[rows.words[ForegroundOffset]+(2u+p.z)*span+index];
        if ((base>>24u)!=0u) return;
        uvec3 rgb=((uvec3(base)>>RGB6Shift)&255u).bgr>>2u;
        uint color=composeOrdinarySprite(packed(rgb,RGB6Shift),product,rows.words[engine+Blend],rows.words[engine+Factors]);
        outputData.pixels[(cmd.slot*2u+p.z)*span+index]=brightnessBGRA(color,rows.words[engine+Brightness]);
        return;
    }
    uint firstKey=ordinaryKey(meta.r,(meta.b>>2u)&7u), secondKey=ordinaryKey(meta.g,meta.b>>5u);
    NativeLayerPair pair=NativeLayerPair(ordinaryStoredColor(product.x,meta.r,meta.b&3u),
        ordinaryStoredColor(product.y,meta.g,0u),firstKey,secondKey);
#ifdef SCALED_RASTER
    uint display=rows.words[engine+DisplayControl];
    if (engineIndex==0u && rows.words[row+RasterEnabled]!=0u && (display&8u)!=0u &&
        (rows.words[engine+Layers]&1u)!=0u && (owners&2u)!=0u) {
        int sx=int(p.x)+int(rows.words[row+Scroll])*int(Scale);
        if (sx>=0 && sx<int(256u*Scale)) {
            uint color=texelFetch(raster,ivec2(sx,p.y),0).r;
            if ((color>>24u)!=0u)
                pair=InsertNativeLayer(pair,color|0x40000000u,0u,rows.words[engine+BGControl]&3u);
        }
    }
#endif
    if (pair.FirstKey==firstKey && (meta.b&3u)==0u) {
        float coverage=smoothstep(0.15,0.45,float(product.w&255u)/255.0);
        if (coverage<1.0) {
            vec4 below=pair.SecondKey==secondKey ? unpackUnorm4x8(product.y) : ordinaryOperandRGBA(pair.Second);
            pair.First=ordinaryColor(mix(below,unpackUnorm4x8(product.x),coverage),meta.r,0u);
        }
    }
    uint first=pair.First>>24u,second=pair.Second>>24u;
    uint blend=rows.words[engine+Blend], factors=rows.words[engine+Factors];
    uint effect=LayerColorEffect(LayerTagMask(first),LayerTagMask(second),LayerTagSpecial(first),first&31u,
        blend,(blend>>6u)&3u,factors&31u,(factors>>8u)&31u,(factors>>16u)&31u,(owners&4u)!=0u);
    uint color=applyEffect(pair.First,pair.Second,effect);
    if (!capture) {
        outputData.pixels[(cmd.slot*2u+p.z)*span+index]=brightnessBGRA(color,rows.words[engine+Brightness]);
        return;
    }
    color=(color&0x003f3f3fu)|0xff000000u;
    uint sampleOffset=phase.y*Scale+phase.x;
    if (mode>=2u) {
        uint b=unpack555(rows.words[row+SourceB+pos.x/2u]>>(16u*(pos.x&1u)));
        if ((rows.words[row+EnhancedB]&(1u<<(pos.x/128u)))!=0u)
            b=rows.words[Feedback+(49152u+pixel)*Scale*Scale+sampleOffset];
        color=blend555(color,b,min(control&31u,16u),min((control>>8u)&31u,16u));
    }
    uint base=196608u+(rows.words[row+CaptureOffset]-196608u)*2u;
    outputData.pixels[(base+pos.x)*Scale*Scale+sampleOffset]=color;
}
)";
}

enum class VulkanScanoutProgram { Native, Enhanced, Spline36, CachedArtwork, CachedArtworkNoText };

inline constexpr bool IsCachedScanout(VulkanScanoutProgram program)
{
    return program == VulkanScanoutProgram::CachedArtwork || program == VulkanScanoutProgram::CachedArtworkNoText;
}

inline std::string ScanoutShader(VulkanScanoutProgram program = VulkanScanoutProgram::Native,bool independentLCD = false,
                                 bool supersample = false)
{
    std::string source = WithLayerCompositionRules("#version 450\n// SHARED_LAYER_COMPOSITION_RULES\n");
    source += "const uint CaptureEndpoints=" + std::to_string(VulkanScanoutLayout::CaptureEndpoints) +
        "u, CaptureTileForeground=" + std::to_string(VulkanScanoutLayout::CaptureTileForeground) +
        "u, CaptureEndpointsControl=" + std::to_string(VulkanScanoutLayout::CaptureEndpointsControl) + "u;\n";
    source += "const uint CapturedBitmapOverlay=" + std::to_string(VulkanScanoutLayout::CapturedBitmapOverlay) +
        "u, CapturedBitmapLayerShift=" + std::to_string(VulkanScanoutLayout::CapturedBitmapLayerShift) +
        "u, CapturedBitmapHalvesShift=" + std::to_string(VulkanScanoutLayout::CapturedBitmapHalvesShift) +
        "u, CapturedOBJOverlay=" + std::to_string(VulkanScanoutLayout::CapturedOBJOverlay) +
        "u, CapturedOBJOverlayControl=" + std::to_string(VulkanScanoutLayout::CapturedOBJOverlayControl) +
        "u, CaptureOverlayEngineB=" + std::to_string(VulkanScanoutLayout::CaptureOverlayEngineB) +
        "u, CaptureOverlayRecording=" + std::to_string(VulkanScanoutLayout::CaptureOverlayRecording) + "u;\n";
    source += "const uint FilterOBJWindow=" + std::to_string(VulkanScanoutLayout::FilterOBJWindow) + "u;\n";
    source += "const uint AffineArtworkCoverage=" + std::to_string(VulkanScanoutLayout::AffineArtworkCoverage) +
        "u, LiveAffineOBJ=" + std::to_string(VulkanScanoutLayout::LiveAffineOBJ) +
        "u, ForegroundPaneMask=" + std::to_string(VulkanScanoutLayout::ForegroundPaneMask) +
        "u, AffineArtworkSupersample=" + std::to_string(VulkanScanoutLayout::AffineArtworkSupersample) +
        "u, MaskedEdgeArtwork=" + std::to_string(VulkanScanoutLayout::MaskedEdgeArtwork) +
        "u, MaskedEdgeBackground=" + std::to_string(VulkanScanoutLayout::MaskedEdgeBackground) +
        "u, MaskedEdgeSprite=" + std::to_string(VulkanScanoutLayout::MaskedEdgeSprite) +
        "u, HybridBitmapStack=" + std::to_string(VulkanScanoutLayout::HybridBitmapStack) +
        "u, OrderedCoverage=" + std::to_string(VulkanScanoutLayout::OrderedCoverage) +
        "u, FractionalBackgroundShift=" + std::to_string(VulkanScanoutLayout::FractionalBackgroundShift) +
        "u, FractionalTextBackground=" + std::to_string(VulkanScanoutLayout::FractionalTextBackground) +
        "u, OpaqueBackgroundUnderlay=" + std::to_string(VulkanScanoutLayout::OpaqueBackgroundUnderlay) +
        "u, CenteredBackgrounds=" + std::to_string(VulkanScanoutLayout::CenteredBackgrounds) +
        "u, CenteredSprites=" + std::to_string(VulkanScanoutLayout::CenteredSprites) +
        "u, PrecisionCompanionOBJ=" + std::to_string(VulkanScanoutLayout::PrecisionCompanionOBJ) +
        "u, DiagnosticModeShift=" + std::to_string(VulkanScanoutLayout::DiagnosticModeShift) +
        "u, NestedArtworkMember=" + std::to_string(VulkanScanoutLayout::NestedArtworkMember) +
        "u, NestedArtworkRoot=" + std::to_string(VulkanScanoutLayout::NestedArtworkRoot) + "u;\n";
    source += "const uint AffineScanlineInterpolationTag=" + std::to_string(AffineScanlineInterpolationTag) + "u;\n";
    source += "const uint WindowedAffineFilterInput=" + std::to_string(VulkanScanoutLayout::WindowedAffineFilterInput) + "u;\n";
    const bool enhanced=program!=VulkanScanoutProgram::Native;
    if (enhanced)
    {
        source += "#define SCANOUT_ENHANCED\n";
        if (independentLCD) source += "#define SCANOUT_NATIVE_LCD\n";
        if (IsCachedScanout(program)) source += "#define SCANOUT_ARTWORK\n";
        if (program==VulkanScanoutProgram::CachedArtworkNoText) source += "#define OMIT_FRACTIONAL_TEXT\n";
        if (supersample) source += "#define SCANOUT_ARTWORK_SUPERSAMPLE\n";
        if (program==VulkanScanoutProgram::Spline36) source += "#define SCANOUT_INLINE_FILTER\n";
    }
    else
    {
        using namespace VulkanScanoutLayout;
        source += "const uint FinalInputOffset=" + std::to_string(FinalInputWords) +
            "u, FinalControlOffset=" + std::to_string(FinalControlWords) +
            "u, HybridRows=" + std::to_string(HybridRowsWords) +
            "u, HybridMetadata=" + std::to_string(HybridMetadataWords) +
            "u, HybridBlack=" + std::to_string(HybridBlackWords) +
            "u, PaneInput=" + std::to_string(PaneInputWords) +
            "u, PaneMetadata=" + std::to_string(PaneMetadataWords) +
            "u, PaneBlack=" + std::to_string(PaneBlackWords) +
            "u, PaneWhite=" + std::to_string(PaneWhiteWords) +
            "u, LiveBlack=" + std::to_string(LiveBlackWords) +
            "u, LiveWhite=" + std::to_string(LiveWhiteWords) +
            "u, LiveEndpointRecording=" + std::to_string(LiveEndpointRecording) +
            "u, HybridWhite=" + std::to_string(HybridWhiteWords) +
            "u, MovieMaskOffset=" + std::to_string(MovieMaskWords) +
            "u, NativeForegroundOffset=" + std::to_string(NativeForegroundWords) +
            "u, NativeCapturePrecision=" + std::to_string(NativeCapturePrecisionWords) +
            "u, FilteredCaptureInput=" + std::to_string(FilteredCaptureInputWords) +
            "u, FilteredCaptureSource=" + std::to_string(FilteredCaptureSource) +
            "u, OrdinaryLayer=" + std::to_string(OrdinaryLayerWords) +
            "u, OrdinaryWindow=" + std::to_string(OrdinaryWindowWords) +
            "u, OrdinaryLayerRecording=" + std::to_string(OrdinaryLayerRecording) +
            "u, BitmapStackRecording=" + std::to_string(BitmapStackRecording) +
            "u, PrecisionCaptureEnabled=" + std::to_string(PrecisionCaptureEnabled) +
            "u, ResolvedCaptureWrite=" + std::to_string(ResolvedCaptureWrite) +
            "u, ResolvedCaptureBankShift=" + std::to_string(ResolvedCaptureBankShift) +
            "u, ResolvedCapture=" + std::to_string(ResolvedCaptureWords) + "u;\n";
    }
    source = WithPixelCenterSampling(WithOBJSourceSampling(WithOBJSourceLayout(WithBGSourceFiltering(WithBGSourceTexel(source + VulkanColorShader +
        (enhanced ? "" : VulkanNativeLayerColorShader) + VulkanScanoutEffects + R"(
layout(local_size_x=128) in;
#define SCANOUT_INPUT 0
)"+ScanoutInputs+R"(
#ifdef SCANOUT_ENHANCED
layout(std430,binding=1) buffer Output { uint words[]; };
#ifdef SCANOUT_ARTWORK
layout(std430,binding=3) readonly buffer ReconstructedOBJ { uint pixels[]; } reconstructedOBJ;
layout(std430,binding=4) readonly buffer ReconstructedBG { uint pixels[]; } reconstructedBG;
#endif
#else
layout(std430,binding=1) buffer Output { uint words[]; };
struct Native3DProducts { uint visual, semantics, compositor; };
layout(std430,binding=3) readonly buffer Resolved3D { Native3DProducts pixels[]; } resolved3D;
#endif
layout(binding=2) uniform usampler2D raster;
#ifdef SCANOUT_NATIVE_LCD
layout(binding=5) uniform usampler2D lcdRaster;
#endif
layout(push_constant) uniform RasterAvailability { uint available, independentLCD, ordinaryPlanes; } rasterState;

uint bgByte(uint engine, uint address) {
    uint base = src.rows[src.first + gl_WorkGroupID.y].engines[engine].bgBase;
    uint offset = address & (engine == 0u ? 524287u : 131071u);
    return (src.bg[base + (offset >> 2u)] >> ((offset & 3u)*8u)) & 255u;
}
int readBGByte(int engine, int address) { return int(bgByte(uint(engine), uint(address))); }
// SHARED_BG_SOURCE_TEXEL

uint paletteColor(uint y, uint engine, uint index, uint tag) {
    uint rgb = e.palette[index >> 1u] >> ((index & 1u)*16u);
    return paletteRGB6(rgb) | (tag<<24u);
}
#ifdef SCANOUT_ENHANCED
uvec2 subpixel()
{
    return uvec2(gl_WorkGroupID.x % src.scale, gl_WorkGroupID.x / src.scale);
}

// SHARED_PIXEL_CENTER_SAMPLING
// Keep 8.8 sample coordinates until source texture lookup. The native sample
// is evaluated by the other dispatch on DS's integer sample grid.
ivec2 presentationOffset(ivec2 dx, ivec2 dy)
{
    ivec2 center = ivec2(2u*subpixel()+1u);
    return dx*center.x + dy*center.y;
}

ivec2 presentationPoint(ivec2 p, ivec2 dx, ivec2 dy)
{
    ivec2 n = presentationOffset(dx,dy);
    int d = int(src.scale)*2;
    return p + (n - mix(ivec2(0),ivec2(d-1),lessThan(n,ivec2(0))))/d;
}

uint feedbackSample(uint stream,uint mask,uint y,uint x,uint fallback)
{
    if ((mask & (1u<<(x/128u)))==0u) return fallback;
    return src.feedback[(stream*49152u+y*256u+x)*src.scale*src.scale+gl_WorkGroupID.x];
}

bool readCaptureSample(uint map, uint address, ivec2 point, out uint color)
{
    if (src.retain==0u || map == 0u || map > 8u || bitCount(map) != 1) return false;
    uint bank = uint(findLSB(map));
    address &= 131071u;
    uint chunk = address/256u;
    if ((src.captureChunks[bank*16u+chunk/32u] & (1u << (chunk%32u))) == 0u) return false;
    uvec2 phase = ((uvec2(point)&255u)*src.scale)>>8u;
    uint word = 196608u + bank*65536u + address/2u;
    color=words[word*src.scale*src.scale+phase.y*src.scale+phase.x];
    return true;
}
#endif

uint backgroundTexel(uint y,uint engine,uint layer,BGRow b,ivec2 p,ivec2 size) {
    // Packed scanlines contain exactly the 256 visible texels. Keep the
    // original index/opacity for native capture and use the latched palette.
    if ((b.tileBase&0x80000000u)!=0u) {
        uint column=uint(p.x);
        bool direct=b.type==5u;
        uint word=src.bg[(b.tileBase&0x3fffffffu)+(column>>(direct?1u:2u))];
        uint pixel=word>>((column&(direct?1u:3u))*(direct?16u:8u));
        uint tag=1u<<layer;
        if (direct) return (pixel&32768u)==0u ? 0u : paletteRGB6(pixel&32767u)|(tag<<24u);
        return (pixel&255u)==0u ? 0u : paletteColor(y,engine,pixel&255u,tag);
    }
    ivec3 sampleData=sampleBGSource(int(engine),p,size,int(b.type),int(b.mapBase),int(b.tileBase),b.paletteBase!=0u);
    if (sampleData.z==0) return 0u;
    uint tag=1u<<layer;
    uint index=uint(sampleData.x);
    if (b.type==5u) return paletteRGB6(index&32767u)|(tag<<24u);
    if (b.paletteBase==0u) return paletteColor(y,engine,index,tag);
    index+=(b.paletteBase-1u+uint(sampleData.y))*256u;
    uint rgb=src.extPalette[engine*8192u+(index>>1u)]>>((index&1u)*16u);
    return paletteRGB6(rgb)|(tag<<24u);
}

#if defined(SCANOUT_INLINE_FILTER) || defined(SCANOUT_ARTWORK)
struct ScanoutBGSource { uint line, engine, layer; BGRow bg; bool clampLayer; };
bool uLayerFilterNoWrap;
vec4 fetchBG(ScanoutBGSource s,ivec2 p,ivec2 size)
{
#ifdef SCANOUT_ARTWORK
    ivec3 decoded=sampleBGSource(int(s.engine),p,size,int(s.bg.type),int(s.bg.mapBase),int(s.bg.tileBase),s.bg.paletteBase!=0u);
    return vec4(0.0,0.0,0.0,decoded.z!=0 ? 1.0 : 0.0);
#else
    uint color=backgroundTexel(s.line,s.engine,s.layer,s.bg,p,size);
    uvec3 stored=((rgb6(color)*4096u/63u)*255u+2048u)>>12u;
    return vec4(vec3(stored)/255.0,color>>24u!=0u ? 1.0 : 0.0);
#endif
}
vec4 fetchBGNearest(ScanoutBGSource s,vec2 pos,ivec2 size)
{
    ivec2 p=ivec2(floor(pos));
    if (s.clampLayer && (any(lessThan(p,ivec2(0))) || any(greaterThanEqual(p,size)))) return vec4(0);
    return fetchBG(s,p&(size-1),size);
}
#define BG_SOURCE_HANDLE ScanoutBGSource
#define BG_SOURCE_TEXEL(source, coord, extent) fetchBG(source,coord,extent)
#define BG_SOURCE_NEAREST(source, pos, extent) fetchBGNearest(source,pos,extent)
#ifdef SCANOUT_ARTWORK
struct CachedBGSource { uint base; ivec2 size; };
vec4 cachedBGTexel(CachedBGSource source,ivec2 p)
{
    return unpackUnorm4x8(reconstructedBG.pixels[source.base+uint(p.y*source.size.x+p.x)]);
}
#define BG_ENHANCED_HANDLE CachedBGSource
#define BG_ENHANCED_SIZE(source) source.size
#define BG_ENHANCED_TEXEL(source, coord, lod) cachedBGTexel(source,coord)
#endif
// SHARED_BG_SOURCE_SPLINE36
#endif

#ifdef SCANOUT_ARTWORK
uint sampleCachedBG(uint base, vec2 point, ivec2 size, bool clampLayer)
{
    vec2 position=point*float(src.artworkScale)-0.5;
    ivec2 low=ivec2(floor(position)), high=low+1;
    if (clampLayer) {
        low=clamp(low,ivec2(0),size-1);
        high=clamp(high,ivec2(0),size-1);
    } else {
        low&=size-1;
        high&=size-1;
    }
    vec2 f=fract(position);
    vec4 a=unpackUnorm4x8(reconstructedBG.pixels[base+uint(low.y*size.x+low.x)]);
    vec4 b=unpackUnorm4x8(reconstructedBG.pixels[base+uint(low.y*size.x+high.x)]);
    vec4 c=unpackUnorm4x8(reconstructedBG.pixels[base+uint(high.y*size.x+low.x)]);
    vec4 d=unpackUnorm4x8(reconstructedBG.pixels[base+uint(high.y*size.x+high.x)]);
    return (packUnorm4x8(mix(mix(a,b,f.x),mix(c,d,f.x),f.y))>>2u)&0x003f3f3fu;
}
#endif

uint sampleBackground(uint y, uint engine, uint layer, uint x, out float coverage, out uint footprint,
                      bool centered,bool directionMask) {
    footprint=0u;
    coverage=1.0;
    BGRow b = e.bg[layer];
    if (b.type >= 6u) return 0u;
    // The scanline already carries the vertical latch. Transform the first
    // screen position of the block and keep its fractional capture phase.
    if ((e.cnt[layer]&64u)!=0u) x-=x%(e.mosaic+1u);
    ivec2 size = ivec2(b.size & 65535u, b.size >> 16u);
    ivec2 origin = ivec2(b.x,b.y) + int(x)*ivec2(b.dx,b.dy);
    ivec2 point = origin;
    bool clampLayer=b.type>=2u && (e.cnt[layer]&8192u)==0u;
#ifdef SCANOUT_ARTWORK
    // The CPU has already checked the neighboring row. Decode its
    // coordinate deltas without another row fetch or per-pixel proof.
    bool interpolate=(uint(b.stepYX)&0xc0000000u)==AffineScanlineInterpolationTag;
    vec2 interpolatedCoord=vec2(0.0);
    if (interpolate) {
        ivec2 words=ivec2(b.stepYX,b.stepYY);
        vec2 d0=vec2(bitfieldExtract(words,0,16));
        vec2 dd=vec2(bitfieldExtract(words,16,5));
        vec2 phase=(vec2(subpixel())+0.5)/float(src.scale);
        float sx=float(x)+phase.x;
        vec2 from=vec2(b.x,b.y)+sx*vec2(b.dx,b.dy);
        interpolatedCoord=(from+phase.y*(d0+sx*dd))/256.0;
        point=ivec2(floor(interpolatedCoord*256.0));
    } else
#endif
#ifdef SCANOUT_ENHANCED
    if (b.type >= 2u && (e.cnt[layer]&64u)==0u)
        point = presentationPoint(point,ivec2(b.dx,b.dy),ivec2(b.stepYX,b.stepYY));
#else
    if (centered && b.type>=2u && ((e.cnt[layer]&64u)==0u || e.mosaic==0u))
        point+=(ivec2(b.dx,b.dy)+ivec2(b.stepYX,b.stepYY))>>1;
#endif
    ivec2 p = point >> 8;
#ifdef SCANOUT_ARTWORK
    if (b.artwork!=0xffffffffu && (b.artwork&OpaqueBackgroundUnderlay)!=0u) {
        ivec2 delta=presentationOffset(ivec2(b.dx,b.dy),ivec2(b.stepYX,b.stepYY));
        vec2 coord=interpolate ? interpolatedCoord : vec2(origin)/256.0+vec2(delta)/float(512u*src.scale);
        if (clampLayer && (any(lessThan(p,ivec2(0))) || any(greaterThanEqual(p,size)))) return 0u;
        return (1u<<(24u+layer))|
            sampleCachedBG(b.artwork&~OpaqueBackgroundUnderlay,coord,size*int(src.artworkScale),clampLayer);
    }
    if (directionMask && (e.stackOptions&(1u<<(FractionalBackgroundShift+layer)))!=0u) {
        vec2 coord=interpolate ? interpolatedCoord : vec2(origin)/256.0+
            vec2(presentationOffset(ivec2(b.dx,b.dy),ivec2(b.stepYX,b.stepYY)))/float(512u*src.scale);
        if (clampLayer && (any(lessThan(coord,vec2(-0.5))) || any(greaterThanEqual(coord,vec2(size)+0.5))))
            return 0u;
        uLayerFilterNoWrap=false;
        CachedBGSource cached=CachedBGSource(b.artwork,size*int(src.artworkScale));
        vec4 sampleColor=FetchEnhancedLayerBilinear(cached,coord/vec2(size),clampLayer);
        ScanoutBGSource nativeSource=ScanoutBGSource(y,engine,layer,b,clampLayer);
        coverage=ConstrainReconstructedCoverage(nativeSource,coord,size,clampLayer,sampleColor.a,footprint);
        // A single untransformed text plane can end exactly at the LCD.
        // Ignore transparent vertical padding only when both visible taps
        // are solid. Corners and inward-facing edges still need the filter.
        if ((y==0u || y==191u) && b.type<=1u && (e.cnt[layer]&64u)==0u &&
            (e.layers&15u)==(1u<<layer)) {
            uint phase=2u*subpixel().y+1u;
            if ((y==0u && phase<src.scale && footprint==12u) ||
                (y==191u && phase>=src.scale && footprint==3u))
                coverage=1.0;
        }
        return coverage<=0.0 ? 0u : ((packUnorm4x8(sampleColor)>>2u)&0x003f3f3fu)|(1u<<(24u+layer));
    }
#endif
    if (clampLayer &&
        (any(lessThan(p,ivec2(0))) || any(greaterThanEqual(p,size)))) return 0u;
#ifdef SCANOUT_ENHANCED
    uint tag=1u<<(24u+layer);
    if (b.type == 5u) {
        if ((b.tileBase&0x40000000u)!=0u) {
            uint saved=feedbackSample(1u,3u,y,x,0u);
            return (saved&0x003f3f3fu)|tag;
        }
        ivec2 coord=p&(size-1);
        uint address=(b.mapBase+2u*uint(coord.y*size.x+coord.x)) & (engine==0u ? 524287u : 131071u);
        uint c;
        if (readCaptureSample(e.bgMap[address>>14u],address,point,c))
            return c>>24u!=0u ? (c&0x003f3f3fu)|tag : 0u;
    }
#ifdef SCANOUT_INLINE_FILTER
    if ((src.bgFilter&1u)!=0u && (e.cnt[layer]&64u)==0u && (b.tileBase&0x80000000u)==0u) {
        uLayerFilterNoWrap=(src.bgFilter&2u)!=0u;
        ivec2 delta=presentationOffset(ivec2(b.dx,b.dy),ivec2(b.stepYX,b.stepYY));
        vec2 pos=vec2(origin)/256.0+vec2(delta)/float(512u*src.scale);
        const vec3 noBackdrop=vec3(0);
        ScanoutBGSource bg=ScanoutBGSource(y,engine,layer,b,clampLayer);
        vec4 c=FetchLayerSpline36(bg,pos,size,clampLayer,false,false,noBackdrop);
        return c.a>0.0 ? packed(uvec3(c.rgb*255.0)>>2u,RGB6Shift)|tag : 0u;
    }
#endif
#endif
    uint color=backgroundTexel(y,engine,layer,b,p&(size-1),size);
#ifdef SCANOUT_ARTWORK
    // The decoded texel still owns coverage and layer effects.
    if (color>>24u!=0u && b.artwork!=0xffffffffu) {
        vec2 coord=interpolate ? interpolatedCoord : vec2(origin)/256.0+
            vec2(presentationOffset(ivec2(b.dx,b.dy),ivec2(b.stepYX,b.stepYY)))/float(512u*src.scale);
        color=(color&0xff000000u)|sampleCachedBG(b.artwork,coord,size*int(src.artworkScale),clampLayer);
    }
#endif
    return color;
}
uint background(uint y,uint engine,uint layer,uint x) {
    float unusedCoverage;
    uint unusedFootprint;
    return sampleBackground(y,engine,layer,x,unusedCoverage,unusedFootprint,false,false);
}
)"+ScanoutOBJRead+R"(
#ifdef SCANOUT_INLINE_FILTER
struct PalettedOBJSource { Sprite sprite; uint scanline, engine; };
vec4 FetchOBJSource(PalettedOBJSource source, ivec2 p)
{
    uint size=source.sprite.size;
    if (any(lessThan(p,ivec2(0))) || any(greaterThanEqual(p,ivec2(size&65535u,size>>16u))))
        return vec4(0.0);
    uint color=palettedOBJ(source.sprite,source.scanline,source.engine,p);
    // Match the UNORM8 source-pass bytes cached by EncodeNativeArtworkColor.
    uvec3 fixedColor=rgb6(color)*4096u/63u;
    uvec3 stored=(fixedColor*255u+2048u)>>12u;
    return vec4(vec3(stored)/255.0, color>>24u!=0u ? 1.0 : 0.0);
}
#define OBJ_SOURCE_HANDLE PalettedOBJSource
// SHARED_OBJ_SOURCE_SPLINE36
#elif defined(SCANOUT_ARTWORK)
struct ScanoutOBJSource { Sprite sprite; uint scanline, engine; };
vec4 FetchOBJContourSource(ScanoutOBJSource source,ivec2 p)
{
    Sprite sprite=source.sprite;
    if (any(lessThan(p,ivec2(0))) || any(greaterThanEqual(p,ivec2(sprite.size&65535u,sprite.size>>16u))))
        return vec4(0.0);
    bool visible=sprite.format==2u ? (objWord(objAddress(sprite,source.engine,p))&32768u)!=0u :
        palettedOBJ(sprite,source.scanline,source.engine,p)>>24u!=0u;
    return vec4(visible ? 1.0 : 0.0);
}
#define OBJ_SOURCE_HANDLE ScanoutOBJSource
#define OBJ_CONTOUR_BOUNDS_ONLY
// SHARED_OBJ_SOURCE_CONTOUR
#undef OBJ_CONTOUR_BOUNDS_ONLY
#undef OBJ_SOURCE_HANDLE

vec4 sampleCachedOBJ(Sprite sprite, vec2 point)
{
    uint scale=src.artworkScale;
    uvec2 extent=uvec2(sprite.size&65535u,sprite.size>>16u);
    if (sprite.artworkRegion!=0u) {
        point+=vec2(sprite.artworkRegion&255u,(sprite.artworkRegion>>8u)&255u);
        extent=uvec2((sprite.artworkRegion>>16u)&255u,sprite.artworkRegion>>24u);
    }
    ivec2 high=ivec2(extent)*int(scale)-1;
    uint diameter=max(extent.x,extent.y);
    uint stride=(diameter>128u ? 192u : diameter>64u ? 128u : 64u)*scale;
    uint base=sprite.artwork*scale*scale;
    vec2 position=point*float(scale)-0.5;
    ivec2 lo=clamp(ivec2(floor(position)),ivec2(0),high), hi=clamp(ivec2(floor(position))+1,ivec2(0),high);
    vec2 f=fract(position);
    vec4 sampleColor=mix(mix(unpackUnorm4x8(reconstructedOBJ.pixels[base+uint(lo.y)*stride+uint(lo.x)]),
                   unpackUnorm4x8(reconstructedOBJ.pixels[base+uint(lo.y)*stride+uint(hi.x)]),f.x),
               mix(unpackUnorm4x8(reconstructedOBJ.pixels[base+uint(hi.y)*stride+uint(lo.x)]),
                   unpackUnorm4x8(reconstructedOBJ.pixels[base+uint(hi.y)*stride+uint(hi.x)]),f.x),f.y);
    // The joined rectangle supplies neighbours across member seams. Only
    // taps outside the entire rectangle contribute transparent coverage.
    if (sprite.artworkRegion!=0u && sprite.format!=2u) {
        vec2 overlap=clamp(min(position+1.0,vec2(high)+1.0-position),0.0,1.0);
        sampleColor.a*=overlap.x*overlap.y;
    }
    return sampleColor;
}

float artworkCoverage(Sprite sprite,uint y,uint engine,vec2 point,float alpha)
{
    if ((sprite.flags&NestedArtworkRoot)!=0u) return alpha;
    if (sprite.artworkRegion!=0u && sprite.format!=2u) {
        // Invert ConnectedOBJSourcePlan's tiled member offset so the
        // authored 2x2 bounds include the neighbouring OAM entries.
        uvec2 origin=uvec2(sprite.artworkRegion&255u,(sprite.artworkRegion>>8u)&255u);
        sprite.base-=(origin.y/8u)*sprite.stride+(origin.x/8u)*(sprite.format==1u?64u:32u);
        sprite.size=((sprite.artworkRegion>>16u)&255u)|((sprite.artworkRegion>>24u)<<16u);
        point+=vec2(origin);
    }
    return ConstrainOBJSourceCoverage(ScanoutOBJSource(sprite,y,engine),point,alpha);
}
#endif

#ifdef SCANOUT_ARTWORK
layout(std430,binding=6) readonly buffer ResolvedOBJ { uint pixels[]; } resolvedOBJ;
uint ordinaryEngine;
uint ResolvedOBJPlane() { return ordinaryEngine; }
#define ArtworkScale src.artworkScale
#define PointOrdinaryRGB (rasterState.ordinaryPlanes&16u)
#define PointOrdinaryAlpha (rasterState.ordinaryPlanes&32u)
#define cmd src
// VULKAN_RESOLVED_OBJ_FETCH
#undef cmd
#undef PointOrdinaryAlpha
#undef PointOrdinaryRGB
#undef ArtworkScale

// The native tag preserves priority, material and row order independently
// of the upscaled mask. An exterior sample must pass the shared boundary test.
uvec3 ordinarySprite(uint engine, uint x, uint y)
{
    ordinaryEngine=engine;
    ivec3 xy=ivec3(x,y,0);
    vec4 color=ResolvedOBJFetch(0,xy,0);
    vec4 flags=ResolvedOBJFetch(0,xy+ivec3(0,0,1),0);
    vec4 coverage=ResolvedOBJFetch(0,xy+ivec3(0,0,2),0);
    MergeResolvedOrdinaryOBJ(ivec2(uvec2(x,y)*src.scale+subpixel()),color,flags,coverage);
    if (color.a==0.0 || coverage.r==0.0) return uvec3(0,0,floatBitsToUint(1.0));
    uint priority=uint(flags.a*255.0+0.5);
    uint order=priority*128u+uint(coverage.b*255.0+0.5);
    uint material=flags.r>0.0 ? 0x80000000u : 0x10000000u;
    return uvec3(((packUnorm4x8(color)>>2u)&0x003f3f3fu)|material,priority|(order<<8u),floatBitsToUint(coverage.r));
}
#endif

// One workgroup owns a row. Each lane samples two pixels before horizontal
// mosaic is applied to the winning OBJ; the OBJ window remains unmosaicked.
shared uvec3 objectRow[2][256];
#ifndef SCANOUT_ENHANCED
shared uvec3 centeredObjectRow[2][256];
#endif
#ifdef SCANOUT_ARTWORK
// The second sprite is visible only below a fractional front edge. Keep
// fractional alpha in float through the final RGB6 rounding, like the
// reference compositor. It is not an authored DS blend coefficient.
shared uvec3 objectBehind[2][256];
#endif
uvec3 sampleObjects(uint y, uint engine, uint x, bool centered
#ifdef SCANOUT_ARTWORK
                    , ivec2 phase, uint firstOrder, out uvec3 behind
#endif
                    )
{
    uint color=0u, flags=0u, window=0u;
    uint movieAddress=0xffffffffu;
#ifdef SCANOUT_INLINE_FILTER
    uint filteredWinner=0xffffffffu;
    vec2 filteredPoint;
#elif defined(SCANOUT_ARTWORK)
    float winnerCoverage=1.0;
    behind=uvec3(0);
    uint winnerOrder=0u, contenders=0u;
    bool fractional=(e.stackOptions&AffineArtworkCoverage)!=0u;
    bool resolved=(rasterState.ordinaryPlanes&(1u<<engine))!=0u;
    if (resolved) {
        uvec3 ordinary=ordinarySprite(engine,x,y);
        if ((rasterState.ordinaryPlanes&(4u<<engine))==0u) return ordinary;
        // A single ordinary surface competes with individual affine
        // fragments. Never expose a second ordinary sprite at a soft edge.
        if (ordinary.x!=0u && (ordinary.y>>8u)>=firstOrder) {
            color=ordinary.x;
            winnerOrder=ordinary.y>>8u;
            flags=ordinary.y&3u;
            winnerCoverage=uintBitsToFloat(ordinary.z);
            contenders=1u;
        }
    }
#endif
    for (uint i=0u; i<e.objCount; ++i) {
        Sprite s=src.objects[e.objBase+i];
#ifdef SCANOUT_ARTWORK
        if (resolved && (s.flags&32u)==0u) continue;
        uint order=(s.flags&3u)*128u+((s.flags>>8u)&127u);
        if (fractional && order<firstOrder) continue;
#endif
        int sx=int(x)-s.left;
        if (sx<0 || int(x)>=s.right) continue;
        ivec2 point=ivec2(s.x,s.y)+sx*ivec2(s.dx,s.dy);
#ifndef SCANOUT_ENHANCED
        if (centered && (s.flags&36u)==32u)
            point+=(ivec2(s.dx,s.dy)+ivec2(s.stepYX,s.stepYY))>>1;
#endif
#ifdef SCANOUT_ENHANCED
        ivec2 sampleOrigin=point;
#ifdef SCANOUT_ARTWORK
        ivec2 delta=2*presentationOffset(ivec2(s.dx,s.dy),ivec2(s.stepYX,s.stepYY))
            +phase.x*ivec2(s.dx,s.dy)+phase.y*ivec2(s.stepYX,s.stepYY);
        int divisor=int(src.scale)*4;
#endif
        // Horizontal mosaic latches the first output sample of the whole
        // OBJ stack, including non-mosaic winners and OBJ-window support.
        if ((s.flags&4u)!=0u && s.format==2u) {
            int scale=int(src.scale);
            // Affine mosaic samples the native screen position before rotation.
            // Ordinary sprites keep their pixel centers, including flipped rows.
            bool affine=(s.flags&32u)!=0u;
            ivec2 offset=affine ? ivec2(0) : (e.objMosaic!=0u ? ivec2(1) : 2*ivec2(subpixel())+1);
            int original=bitfieldExtract(int(s.artworkRegion),0,8);
            int latched=bitfieldExtract(int(s.artworkRegion),8,8);
            int shift=int(s.artworkRegion>>16u);
            int minimum=0;
            if (affine) minimum=-int(s.size>>16u)*scale;
            else if (s.stepYY<0) {
                original=int(s.size>>16u)-original;
                latched=int(s.size>>16u)-latched;
                point.y+=256;
                offset.y=-offset.y;
            }
            int preY=original*2*scale+offset.y;
            int dy=SpriteMosaicNumerator(preY,1,preY,minimum,shift,scale)-latched*2*scale;
            ivec2 dx=ivec2(s.dx,s.dy);
            if (s.dx<0 && !affine) point.x+=256;
            ivec2 fine=(point*(2*scale)+dx*offset.x+ivec2(s.stepYX,affine ? s.stepYY : 256)*dy)>>9;
            // Round upward when translating back to 8.8 so a non-power of
            // two grid selects the exact same texel in readCaptureSample.
            point=(fine*256+scale-1)/scale;
            if (any(lessThan(fine,ivec2(0)))) continue;
        } else if ((s.flags&4u)==0u) {
            if ((s.flags&32u)==0u) point += ivec2(s.dx<0 ? 255 : 0, s.stepYY<0 ? 255 : 0);
            if (e.objMosaic!=0u) {
                ivec2 n=ivec2(s.dx,s.dy)+ivec2(s.stepYX,s.stepYY);
                int d=int(src.scale)*2;
                point+=(n-mix(ivec2(0),ivec2(d-1),lessThan(n,ivec2(0))))/d;
            } else if (s.format==2u && src.retain!=0u && (s.flags&32u)!=0u) {
                // Floor once on the retained grid. Rounding first to 8.8
                // loses a phase at exact boundaries on grids such as 3x.
                int scale=int(src.scale);
#ifdef SCANOUT_ARTWORK
                ivec2 fine=(point*(4*scale)+delta)>>10;
#else
                ivec2 fine=(point*(2*scale)+presentationOffset(ivec2(s.dx,s.dy),ivec2(s.stepYX,s.stepYY)))>>9;
#endif
                if (any(lessThan(fine,ivec2(0)))) continue;
                point=(fine*256+scale-1)/scale;
            } else
#ifdef SCANOUT_ARTWORK
            point+=(delta-mix(ivec2(0),ivec2(divisor-1),lessThan(delta,ivec2(0))))/divisor;
#else
            point=presentationPoint(point,ivec2(s.dx,s.dy),ivec2(s.stepYX,s.stepYY));
#endif
        }
#endif
        ivec2 p=point>>8;
        if (any(lessThan(p,ivec2(0))) || any(greaterThanEqual(p,ivec2(s.size&65535u,s.size>>16u)))) continue;
#ifdef SCANOUT_ARTWORK
        if ((e.winMask&FilterOBJWindow)!=0u && (s.flags&8u)!=0u) {
            if ((s.flags&32u)==0u)
                sampleOrigin+=ivec2(s.dx<0 ? 256 : 0, s.stepYY<0 ? 256 : 0);
            vec2 center=vec2(sampleOrigin)/256.0+vec2(delta)/float(256*divisor);
            float alpha=SampleOBJWindowCoverage(ScanoutOBJSource(s,y,engine),center);
            uint weight=uint(alpha*255.0+0.5);
            // Select the inside stack wherever it contributes. Reserve the
            // high byte of the flag word for this mask-only LCD path.
            window=max(window,weight==0u ? 0u : 8u|(weight<<24u));
            continue;
        }
#endif
        uint color6;
        uint addr=0xffffffffu;
#ifndef SCANOUT_ENHANCED
        uint resolvedAddress=0xffffffffu;
#endif
        bool visible;
        if (s.format==2u) {
            addr=objAddress(s,engine,p);
            uint word=objWord(addr);
            visible=(word & 32768u)!=0u;
            color6=paletteRGB6(word&32767u);
#ifdef SCANOUT_ENHANCED
            uint address = addr & (engine==0u ? 262143u : 131071u);
            uint c;
            if (readCaptureSample(e.objMap[address>>14u],address,point,c)) {
                visible=c>>24u!=0u;
                color6=c&0x003f3f3fu;
            }
#else
            // Native-size LCDs can still display a captured RGB6 sample.
            // Guest composition always decodes the actual RGB555 operand.
            if (centered && (e.stackOptions&PrecisionCompanionOBJ)!=0u) {
                uint address=addr&131071u;
                uint mapping=e.objMap[address>>14u];
                if (mapping!=0u && mapping<=8u && bitCount(mapping)==1 &&
                    (src.precisionCapture&mapping)!=0u && address<98304u) {
                    uint c=words[NativeCapturePrecision+uint(findLSB(mapping))*65536u+address/2u];
                    visible=c>>24u!=0u;
                    color6=c&0x003f3f3fu;
                    if (((src.precisionCapture>>ResolvedCaptureBankShift)&mapping)!=0u)
                        resolvedAddress=uint(findLSB(mapping))*49152u+address/2u;
                }
            }
#endif
        } else {
            uint c=palettedOBJ(s,y,engine,p);
            visible=c>>24u!=0u;
            color6=c&0x00ffffffu;
        }
#ifdef SCANOUT_ARTWORK
        float coverage=1.0;
        vec4 cached=vec4(0.0);
        vec2 filteredPoint=vec2(sampleOrigin)/256.0+vec2(delta)/float(256*divisor);
        if (s.artwork!=0xffffffffu) {
            cached=sampleCachedOBJ(s,filteredPoint);
            if ((e.stackOptions&LiveAffineOBJ)!=0u) {
                // At most one isolated source covers this sample. Carry the
                // filtered sample alongside the unmodified capture winner.
                cached.a=artworkCoverage(s,y,engine,filteredPoint,cached.a);
                behind.x=packUnorm4x8(cached);
            }
        }
        if (fractional) {
            if ((s.flags&8u)!=0u) continue;
            // The reconstructed sample consumes the combined product once.
            if ((s.flags&NestedArtworkMember)!=0u) continue;
            if (s.artwork!=0xffffffffu && src.artworkMask!=0u) {
                coverage=artworkCoverage(s,y,engine,filteredPoint,cached.a);
                visible=coverage>0.0;
            }
            if (visible) {
                ++contenders;
                uint candidate=color6|(s.flags&0xff000000u);
                if (s.artwork!=0xffffffffu)
                    candidate=(candidate&0xff000000u)|((packUnorm4x8(vec4(cached.rgb,1.0))>>2u)&0x003f3f3fu);
                if (color==0u || order<winnerOrder) {
                    behind=color==0u ? uvec3(0) : uvec3(color,winnerOrder<<8u,floatBitsToUint(winnerCoverage));
                    color=candidate;
                    flags=s.flags&39u;
                    winnerCoverage=coverage;
                    winnerOrder=order;
                } else if (behind.x==0u || order<(behind.y>>8u)) {
                    behind=uvec3(candidate,order<<8u,floatBitsToUint(coverage));
                }
            }
            continue;
        }
#endif
        if ((s.flags&8u)!=0u) {
            if (visible) window=8u;
        } else if (color==0u || (visible && (s.flags&3u)<(flags&3u))) {
#ifdef SCANOUT_ARTWORK
            flags=s.flags&39u;
#else
            flags=s.flags&7u;
#endif
            if (visible) {
                color=color6|(s.flags&0xff000000u);
#ifndef SCANOUT_ENHANCED
                if ((e.stackOptions&LiveAffineOBJ)!=0u) flags|=s.flags&32u;
                if (e.movieLayer==16u) {
                    const bool straight=s.dx==256 && s.dy==0 && s.stepYX==0 && s.stepYY==256 && (s.flags&4u)==0u;
                    movieAddress=straight ? addr&(engine==0u ? 262143u : 131071u) : 0xffffffffu;
                    if (addr==0xffffffffu) movieAddress=addr;
                } else movieAddress=resolvedAddress; // Postprocessing source, otherwise unused.
#endif
#ifdef SCANOUT_ARTWORK
                if (s.artwork!=0xffffffffu && (e.stackOptions&LiveAffineOBJ)==0u)
                    color=(color&0xff000000u)|((packUnorm4x8(vec4(cached.rgb,1.0))>>2u)&0x003f3f3fu);
#elif defined(SCANOUT_INLINE_FILTER)
                filteredWinner=0xffffffffu;
                // The output-grid winner supplies opacity, OAM order and effects.
                // Filter only its source color before layer composition.
                if (src.filterOBJ!=0u && s.format!=2u && (s.flags&36u)==32u) {
                    filteredWinner=e.objBase+i;
                    ivec2 delta=presentationOffset(ivec2(s.dx,s.dy),ivec2(s.stepYX,s.stepYY));
                    filteredPoint=vec2(sampleOrigin)/256.0+vec2(delta)/float(512u*src.scale);
                }
#endif
            }
        }
    }
#ifdef SCANOUT_ARTWORK
    // Most samples finish with the first two operands. Mark the rare samples
    // whose residual coverage needs a later sprite in DS priority/OAM order.
    if (contenders>2u && winnerCoverage<1.0 && uintBitsToFloat(behind.z)<1.0) behind.y|=1u<<31u;
    flags|=winnerOrder<<8u;
    movieAddress=floatBitsToUint(winnerCoverage);
#elif defined(SCANOUT_INLINE_FILTER)
    if (filteredWinner!=0xffffffffu) {
        PalettedOBJSource source=PalettedOBJSource(src.objects[filteredWinner],y,engine);
        vec4 artwork=SampleOBJSourceSpline36(source,filteredPoint,true);
        color=(color&0xff000000u)|((packUnorm4x8(artwork)>>2u)&0x003f3f3fu);
    }
#endif
    return uvec3(color,flags|window,movieAddress);
}

uvec3 rowObject(uint y,uint engine,uint x,bool centered)
{
#ifndef SCANOUT_ENHANCED
    uint options=CenteredSprites|((src.precisionCapture&15u)!=0u ? PrecisionCompanionOBJ : 0u);
    if (centered && (e.stackOptions&options)!=0u) return centeredObjectRow[engine][x];
#endif
    return objectRow[engine][x];
}

uvec3 mosaicObject(uint y,uint engine,uint x,bool centered)
{
    uint width=e.objMosaic+1u;
    uint first=x-x%width;
    uvec3 latched=rowObject(y,engine,first,centered);
    for (uint i=first+1u;i<=x;++i) {
        uvec3 current=rowObject(y,engine,i,centered);
        if (ShouldLatchOBJMosaic(i-first,(current.y&4u)!=0u,(latched.y&4u)!=0u,current.y&3u,latched.y&3u))
            latched=current;
    }
    return latched;
}

#ifdef SCANOUT_ARTWORK
bool nativePaneAffineOwner(uint y,uint engine,uint x)
{
    // The CPU certifies a top text pane in front of live BG0 and ordinary
    // paletted OBJ. Only priority and native OAM order can hide an affine OBJ
    // here. Use the guest sample, not the enhanced subpixel origin.
    uint priority=e.cnt[0]&3u;
    for (uint layer=1u;layer<4u;++layer)
        if ((e.layers&(1u<<layer))!=0u && e.bg[layer].type<7u)
            priority=min(priority,e.cnt[layer]&3u);
    uint best=priority+1u;
    bool affine=false;
    for (uint n=0u;n<e.objCount;++n) {
        Sprite sprite=src.objects[e.objBase+n];
        uint prio=sprite.flags&3u;
        if (prio>=best || int(x)<sprite.left || int(x)>=sprite.right) continue;
        ivec2 pos=(ivec2(sprite.x,sprite.y)+(int(x)-sprite.left)*ivec2(sprite.dx,sprite.dy))>>8;
        if (any(lessThan(pos,ivec2(0))) || any(greaterThanEqual(pos,ivec2(sprite.size&65535u,sprite.size>>16u)))) continue;
        if (palettedOBJ(sprite,y,engine,pos)>>24u==0u) continue;
        affine=(sprite.flags&32u)!=0u;
        best=prio;
        if (prio==0u) break;
    }
    return affine;
}

bool nativeSpriteCoversText(uint y,uint engine,uint x,uint priority)
{
    if ((e.layers&16u)==0u) return false;
    for (uint i=0u;i<e.objCount;++i) {
        Sprite sprite=src.objects[e.objBase+i];
        if ((sprite.flags&8u)!=0u || (sprite.flags&3u)>priority ||
            int(x)<sprite.left || int(x)>=sprite.right) continue;
        ivec2 p=(ivec2(sprite.x,sprite.y)+(int(x)-sprite.left)*ivec2(sprite.dx,sprite.dy))>>8;
        if (any(lessThan(p,ivec2(0))) || any(greaterThanEqual(p,ivec2(sprite.size&65535u,sprite.size>>16u)))) continue;
        if (sprite.format==2u ? (objWord(objAddress(sprite,engine,p))&32768u)!=0u :
                palettedOBJ(sprite,y,engine,p)>>24u!=0u) return true;
    }
    return false;
}

uint maskedArtworkOwners(uint y,uint engine,uint x,NativeLayerPair pair)
{
    uint owner=0u;
    uint tag=pair.First>>24u;
    if ((e.stackOptions&MaskedEdgeSprite)!=0u && tag==16u && (objectRow[engine][x].y&32u)==0u)
    {
        // The reconstructed fringe may extend beyond the native sprite.
        // Only native owners may seed the additional contour pass.
        ordinaryEngine=engine;
        if ((rasterState.ordinaryPlanes&(1u<<engine))==0u ||
            ResolvedOBJFetch(0,ivec3(x,y,0),0).a>0.0)
            owner=1u;
    }
    if ((e.stackOptions&MaskedEdgeBackground)==0u) return owner;
    for (uint layer=0u;layer<4u;++layer) {
        BGRow text=e.bg[layer];
        if (text.type>1u || text.artwork==0xffffffffu) continue;
        uint priority=e.cnt[layer]&3u;
        // Text is the highest enabled BG. Its binary native ownership
        // survives reconstruction, but neither native nor output-grid OBJ
        // in front of it should be treated as part of its contour.
        if (pair.FirstKey<LayerOrderKey(layer,priority) || nativeSpriteCoversText(y,engine,x,priority)) break;
        ivec2 size=ivec2(text.size&65535u,text.size>>16u);
        ivec2 pos=(ivec2(text.x,text.y)+int(x)*ivec2(text.dx,text.dy))>>8;
        if (backgroundTexel(y,engine,layer,text,pos&(size-1),size)>>24u!=0u) owner|=2u;
        break;
    }
    return owner;
}
#endif

uint windowPermissions(uint y,uint engine,uint x,bool centered,int objectWindow) {
    bool w0 = InsideWindowRegion(x,e.winPos[0],e.winPos[1],e.winMask&7u);
    bool w1 = InsideWindowRegion(x,e.winPos[2],e.winPos[3],(e.winMask>>3u)&7u);
    bool obj=objectWindow<0 ? (rowObject(y,engine,x,centered).y&8u)!=0u : objectWindow!=0;
#ifdef SCANOUT_ENHANCED
    if (objectWindow<0 && e.objMosaic!=0u && (e.display&32768u)!=0u)
        obj=(mosaicObject(y,engine,x,centered).y&8u)!=0u;
#endif
    return SelectWindowPermissions(e.winRegs,w0,w1,(e.display&32768u)!=0u && obj);
}

// Diagnostic colors are a presentation consumer, never a native LCD or
// display-capture operand. The Hybrid endpoints keep their material colors.
uint diagnosticScene(uint color,uint tag,uint mode,bool live,bool filtered)
{
    if (mode==0u) return color;
    vec3 base=vec3(rgb6(color)<<2u)/255.0;
    vec3 rgb=ApplyDiagnosticTint(base,DiagnosticSourceColor(int(LayerTagMask(tag)),int(LayerTagSpecial(tag)),filtered,false));
    if (!live && mode==2u) rgb=vec3(0.42);
    if (!live && mode==3u) {
        float overlay=max(max(base.r,base.g),base.b);
        rgb=mix(base*0.2,vec3(1.0,1.0,0.0)*max(overlay,0.35),0.85);
    }
    return packed(uvec3(round(rgb*255.0))>>2u,RGB6Shift)|0xff000000u;
}
struct TextArtworkUnderlay { NativeLayerPair Pair; uint Layer; uint NativeText; float Coverage; };
#ifdef SCANOUT_ARTWORK
// Private to this invocation. Retain all visible operands until the final
// coverage decision instead of losing layers below the native top pair.
uvec4 orderedColors;
vec4 orderedWeights;
#endif
bool hasSpriteSamples(uint y,uint engine)
{
#ifdef SCANOUT_ARTWORK
    if ((rasterState.ordinaryPlanes&(1u<<engine))!=0u) return true;
#endif
    return e.objCount!=0u;
}
void insertObjects(inout NativeLayerPair pair,inout float backgroundCoverage,
                   uint y,uint engine,uint x,uint mask,bool centered) {
    if ((e.layers & mask & 16u)!=0u && hasSpriteSamples(y,engine)) {
        uvec3 sprite=mosaicObject(y,engine,x,centered);
        pair=InsertNativeLayer(pair,sprite.x,4u,sprite.y&3u);
        if (pair.FirstKey==LayerOrderKey(4u,sprite.y&3u)) backgroundCoverage=1.0;
    }
}
NativeLayerPair collectLayers(uint y,uint engine,uint x,bool includeOBJ,out uint mask,out float backgroundCoverage,bool centered,
                              int objectWindow,out TextArtworkUnderlay under) {
    mask=windowPermissions(y,engine,x,centered,objectWindow);
    NativeLayerPair pair = NativeLayerPair(paletteColor(y,engine,0u,32u),0u,26u,27u);
    under=TextArtworkUnderlay(pair,4u,0u,1.0);
    backgroundCoverage=1.0;
    bool directionMask=true;
    uint bg2Edge=0u, bg3Edge=0u;
#ifdef SCANOUT_ARTWORK
    // The supersampling path decides OBJ ownership separately at each tap.
    // Otherwise the winning layer decides how to resolve coverage below.
    directionMask=(e.stackOptions&AffineArtworkSupersample)==0u;
    orderedColors=uvec4(0u);
    orderedWeights=vec4(1.0);
#ifndef OMIT_FRACTIONAL_TEXT
    // Resolve only the front eligible text plane fractionally. Its lower
    // companions (including other filtered text) remain ordinary operands.
    uint textLayer=4u,textKey=26u;
    if ((e.stackOptions&FractionalTextBackground)!=0u)
        for (uint layer=0u;layer<4u;++layer) {
            uint key=LayerOrderKey(layer,e.cnt[layer]&3u);
            // With no effective BG effect the target bits can still
            // select the lower operand of a semitransparent sprite.
            bool neutral=(e.blend&192u)==0u || ((e.blend&128u)!=0u && (e.factors&0x1f0000u)==0u);
            if ((e.layers&mask&(1u<<layer))!=0u && (neutral || (e.blend&(0x101u<<layer))==0u) &&
                e.bg[layer].type<=1u && e.bg[layer].artwork!=0xffffffffu &&
                (e.bg[layer].artwork&OpaqueBackgroundUnderlay)==0u && key<textKey) {
                textLayer=layer;
                textKey=key;
            }
        }
#endif
#endif
    for (uint layer=0u;layer<4u;layer++) {
        if ((e.layers & mask & (1u<<layer))==0u) continue;
        float coverage;
        uint footprint;
        uint color=sampleBackground(y,engine,layer,x,coverage,footprint,centered,directionMask);
#ifdef SCANOUT_ARTWORK
        if ((e.stackOptions&OrderedCoverage)!=0u) {
            orderedColors[layer]=color;
            if (color!=0u) orderedWeights[layer]=clamp(coverage,0.0,1.0);
        }
        if (coverage>0.0 && coverage<1.0) {
            if (layer==2u) bg2Edge=footprint;
            if (layer==3u) bg3Edge=footprint;
        }
#endif
#if defined(SCANOUT_ARTWORK) && !defined(OMIT_FRACTIONAL_TEXT)
        if ((e.stackOptions&FractionalTextBackground)!=0u) {
            if (layer==textLayer) {
                under.Layer=layer;
                under.NativeText=color;
            } else {
                under.Pair=InsertNativeLayer(under.Pair,color,layer,e.cnt[layer]&3u);
                if (under.Pair.FirstKey==LayerOrderKey(layer,e.cnt[layer]&3u)) under.Coverage=coverage;
            }
        }
#endif
        pair = InsertNativeLayer(pair,color,layer,e.cnt[layer]&3u);
        if (pair.FirstKey==LayerOrderKey(layer,e.cnt[layer]&3u)) backgroundCoverage=coverage;
    }
#ifdef SCANOUT_ARTWORK
    // With two aligned affine planes cut out along the same edge, the
    // uncovered fraction exposes the backdrop, never the other page's RGB.
    // Keep both operands for effects, different transforms and other stacks.
    if (bg2Edge!=0u && bg2Edge==bg3Edge && (mask&e.layers&15u)==12u &&
        (e.blend&192u)==0u && e.bg[2].type>=2u && e.bg[3].type>=2u &&
        e.bg[2].x==e.bg[3].x && e.bg[2].y==e.bg[3].y &&
        e.bg[2].dx==e.bg[3].dx && e.bg[2].dy==e.bg[3].dy &&
        e.bg[2].stepYX==e.bg[3].stepYX && e.bg[2].stepYY==e.bg[3].stepYY) {
        pair.Second=paletteColor(y,engine,0u,32u);
        pair.SecondKey=26u;
    }
#endif
    if (includeOBJ) insertObjects(pair,backgroundCoverage,y,engine,x,mask,centered);
    return pair;
}
NativeLayerPair collectLayers(uint y,uint engine,uint x,bool includeOBJ,out uint mask,out float backgroundCoverage,bool centered,
                              int objectWindow) {
    TextArtworkUnderlay unused;
    return collectLayers(y,engine,x,includeOBJ,mask,backgroundCoverage,centered,objectWindow,unused);
}
NativeLayerPair collectLayers(uint y,uint engine,uint x,bool includeOBJ,out uint mask) {
    float unusedCoverage;
    return collectLayers(y,engine,x,includeOBJ,mask,unusedCoverage,false,-1);
}

NativeLayerPair insert3D(NativeLayerPair pair,uint mask,uint y,uint engine,uint color3D)
{
    if ((color3D>>24u)==0u || e.bg[0].type!=6u || (mask&e.layers&1u)==0u) return pair;
    return InsertNativeLayer(pair,color3D|0x40000000u,0u,e.cnt[0]&3u);
}

uint layerEffect(NativeLayerPair pair,uint mask,uint y,uint engine) {
    return scanoutEffect(pair,mask,e.blend,e.factors);
}
uint completeLayers(NativeLayerPair pair,uint mask,uint y,uint engine,float coverage,uint resolve) {
    return scanoutColor(pair,mask,e.blend,e.factors,coverage,resolve);
}
#ifdef SCANOUT_ARTWORK
uint resolveArtworkBackground(NativeLayerPair layers,uint scene,float coverage,uint mask,uint y,uint engine)
{
    if (coverage>=1.0) return scene;
    // The uncovered part of a tile edge exposes the next layer as the
    // winner. Test its own brightness target bit before mixing the endpoints.
    uint uncovered=layers.Second;
    if ((e.blend&128u)!=0u)
        uncovered=completeLayers(NativeLayerPair(layers.Second,0u,layers.SecondKey,27u),mask,y,engine,1.0,0u);
    return packed(uvec3(ResolvePresentationCoverage(ivec4(ivec3(rgb6(uncovered)),0),
        ivec4(ivec3(rgb6(scene)),0),coverage).rgb),RGB6Shift)|0xff000000u;
}

uint composeArtwork(NativeLayerPair under,float underCoverage,uint mask,uint y,uint engine,uint x,ivec2 phase,uvec3 first,uvec3 second);

#ifndef OMIT_FRACTIONAL_TEXT
uint completeTextArtworkEndpoint(NativeLayerPair bg,float coverage,uint mask,uint y,uint engine,uint x,uvec3 sprite)
{
    if ((e.stackOptions&AffineArtworkCoverage)!=0u && uintBitsToFloat(sprite.z)<1.0)
        return composeArtwork(bg,coverage,mask,y,engine,x,ivec2(0),sprite,objectBehind[engine][x]);
    NativeLayerPair pair=InsertNativeLayer(bg,sprite.x,4u,sprite.y&3u);
    uint scene=completeLayers(pair,mask,y,engine,1.0,0u);
    return pair.FirstKey==bg.FirstKey ? resolveArtworkBackground(bg,scene,coverage,mask,y,engine) : scene;
}

uint resolveTextArtwork(TextArtworkUnderlay under,uint mask,uint y,uint engine,uint x,uint scene)
{
    uint layer=under.Layer;
    if (layer>=4u) return scene;
    uint priority=e.cnt[layer]&3u;
    uint key=LayerOrderKey(layer,priority);
    if (under.Pair.FirstKey<key) return scene;
    const uvec3 noSprite=uvec3(0u,0u,floatBitsToUint(1.0));
    uvec3 sprite=(e.layers&mask&16u)!=0u && hasSpriteSamples(y,engine) ? mosaicObject(y,engine,x,false) : noSprite;
    if (sprite.x!=0u && LayerOrderKey(4u,sprite.y&3u)<key && uintBitsToFloat(sprite.z)>=1.0)
        return scene; // Opaque, closer OBJ hides the entire text edge.
    BGRow b=e.bg[layer];
    ivec2 size=ivec2(b.size&65535u,b.size>>16u);
    ivec2 origin=ivec2(b.x,b.y)+int(x)*ivec2(b.dx,b.dy);
    ivec2 delta=presentationOffset(ivec2(b.dx,b.dy),ivec2(b.stepYX,b.stepYY));
    vec2 coord=vec2(origin)/256.0+vec2(delta)/float(512u*src.scale);
    uLayerFilterNoWrap=false;
    CachedBGSource cached=CachedBGSource(b.artwork,size*int(src.artworkScale));
    vec4 color=FetchEnhancedLayerBilinear(cached,coord/vec2(size),false);
    ScanoutBGSource nativeSource=ScanoutBGSource(y,engine,layer,b,false);
    float coverage=ConstrainReconstructedCoverage(nativeSource,coord,size,false,color.a);
    bool owns=under.NativeText!=0u;
    if (owns ? coverage>=1.0 : coverage<=0.0) return scene;

    // Resolve the two completed scenes, not just the two native operands.
    // Removing the sign/logo can reveal an ordered stack of partially
    // covered sprites as well as the background's own completed blend.
    // The native text sample already supplied one of the two scenes.
    // Only the opposite endpoint needs another sprite stack evaluation.
    if (!owns) {
        uint text=((packUnorm4x8(color)>>2u)&0x003f3f3fu)|(1u<<(24u+layer));
        under.Pair=InsertNativeLayer(under.Pair,text,layer,priority);
        under.Coverage=1.0;
    }
    uint other=completeTextArtworkEndpoint(under.Pair,under.Coverage,mask,y,engine,x,sprite);
    uint uncovered=owns ? other : scene;
    uint covered=owns ? scene : other;
    return packed(uvec3(ResolvePresentationCoverage(ivec4(ivec3(rgb6(uncovered)),0),
        ivec4(ivec3(rgb6(covered)),0),coverage).rgb),RGB6Shift)|0xff000000u;
}
#endif
#endif
#ifdef SCANOUT_ARTWORK
uint composeArtwork(NativeLayerPair under,float underCoverage,uint mask,uint y,uint engine,uint x,ivec2 phase,uvec3 first,uvec3 second)
{
    if ((mask&16u)==0u)
        return resolveArtworkBackground(under,completeLayers(under,mask,y,engine,1.0,0u),underCoverage,mask,y,engine);
    NativeLayerPair pair=InsertNativeLayer(under,first.x,4u,first.y&3u);
    uint scene=completeLayers(pair,mask,y,engine,1.0,0u);
    float front=uintBitsToFloat(first.z);
    if (front>=1.0) return scene;
    // Keep the original operands for DS effects, but mix the sprite edge over
    // the completed background. Otherwise any nonzero BG coverage exposes
    // its straight RGB at full opacity through a fractional OBJ edge.
    uvec3 underlay=rgb6(resolveArtworkBackground(under,completeLayers(under,mask,y,engine,1.0,0u),underCoverage,mask,y,engine));
    if (second.x==0u)
        return packed(uvec3(ResolvePresentationCoverage(ivec4(ivec3(underlay),0),ivec4(ivec3(rgb6(scene)),0),front).rgb),
            RGB6Shift)|0xff000000u;
    NativeLayerPair next=InsertNativeLayer(under,second.x,4u,(second.y>>15u)&3u);
    float following=ExposedOBJCoverage(LayerOrderKey(4u,(second.y>>15u)&3u),under.FirstKey,uintBitsToFloat(second.z));
    vec3 color=vec3(rgb6(scene))*front;
    float remaining=1.0-front;
    AccumulateOBJScene(color,remaining,vec3(rgb6(completeLayers(next,mask,y,engine,1.0,0u))),following);
    if ((second.y>>31u)!=0u) {
        uint order=((second.y>>8u)&511u)+1u;
        for (uint i=0u;i<e.objCount && remaining>0.0;++i) {
            uvec3 unused;
            uvec3 sprite=sampleObjects(y,engine,x,false,phase,order,unused);
            if (sprite.x==0u) break;
            float coverage=ExposedOBJCoverage(LayerOrderKey(4u,sprite.y&3u),under.FirstKey,uintBitsToFloat(sprite.z));
            NativeLayerPair tail=InsertNativeLayer(under,sprite.x,4u,sprite.y&3u);
            AccumulateOBJScene(color,remaining,vec3(rgb6(completeLayers(tail,mask,y,engine,1.0,0u))),coverage);
            order=((sprite.y>>8u)&511u)+1u;
        }
    }
    color+=vec3(underlay)*remaining;
    return packed(uvec3(clamp(color+0.5,0.0,63.0)),RGB6Shift)|0xff000000u;
}
// A completed scene only depends on its first two visible backgrounds.
// Accumulate their joint coverage in priority order. Choices behind the
// second winner sum to one, including when artwork exposes the BG pair.
uint resolveOrderedLayers(uint y,uint engine,uint x,uint mask,uint raster,bool fractionalOBJ)
{
    const uint backdropSlot=16u;
    const uint emptySlot=17u;
    uint backdrop=paletteColor(y,engine,0u,32u);
    uvec4 colors=orderedColors;
    vec4 weights=orderedWeights;
    NativeLayerPair bg3D=insert3D(NativeLayerPair(backdrop,0u,26u,27u),mask,y,engine,raster);
    if (bg3D.FirstKey<26u) {
        // Raster replaces BG0. Its alpha belongs to the native color effect.
        colors.x=bg3D.First;
        weights.x=1.0;
    }
    bool hasOBJ=(e.layers&mask&16u)!=0u && hasSpriteSamples(y,engine);
    uvec3 obj=uvec3(0u);
    if (hasOBJ) obj=mosaicObject(y,engine,x,false);
    bool artwork=hasOBJ && fractionalOBJ;
    bool secondTargets=(e.blend&0x3f00u)!=0u;
    bool plain=!artwork && (e.blend&192u)==0u &&
        (!secondTargets || (bg3D.FirstKey==26u && LayerTagSpecial(obj.x>>24u)==0u));

    // One bit per (priority, BG number). The low bit wins ties. Keep
    // native order keys for inserting OBJ, which wins a tie with any BG.
    uint live=1u<<backdropSlot;
    for (uint i=0u;i<4u;++i)
        if ((colors[i]>>24u)!=0u) live|=1u<<((e.cnt[i]&3u)*4u+i);

    float remaining=1.0;
    vec3 sum=vec3(0);
    while (live!=0u && remaining>0.0) {
        uint slot=uint(findLSB(live));
        live&=live-1u;
        uint i=slot&3u;
        uint first=slot==backdropSlot?backdrop:colors[i];
        uint key=slot==backdropSlot?26u:LayerOrderKey(i,slot>>2u);
        float coverage=slot==backdropSlot?1.0:weights[i];
        float weight=remaining*coverage;
        remaining*=1.0-coverage;

        NativeLayerPair front=NativeLayerPair(first,0u,key,27u);
        if (!artwork && hasOBJ) front=InsertNativeLayer(front,obj.x,4u,obj.y&3u);
        if (plain) {
            sum+=weight*vec3(rgb6(front.First));
            continue;
        }
        // A sprite in front already fixes both operands. Fractional artwork
        // also needs the original BG pair for the uncovered part of the edge.
        bool needsSecond=artwork || (front.FirstKey==key && secondTargets &&
            ((e.blend&192u)==64u || LayerTagSpecial(first>>24u)!=0u));
        uint tail=needsSecond?live:0u;
        for (;;) {
            uint next=tail==0u?emptySlot:uint(findLSB(tail));
            uint j=next&3u;
            float secondCoverage=next>=backdropSlot?1.0:weights[j];
            NativeLayerPair pair=front;
            if (next<emptySlot) {
                uint secondKey=next==backdropSlot?26u:LayerOrderKey(j,next>>2u);
                if (secondKey<pair.SecondKey) {
                    pair.Second=next==backdropSlot?backdrop:colors[j];
                    pair.SecondKey=secondKey;
                }
            }
            uint color;
            if (artwork)
                color=composeArtwork(pair,1.0,mask,y,engine,x,ivec2(0),obj,objectBehind[engine][x]);
            else color=completeLayers(pair,mask,y,engine,1.0,0u);
            sum+=weight*secondCoverage*vec3(rgb6(color));
            if (secondCoverage==1.0) break;
            weight*=1.0-secondCoverage;
            tail&=tail-1u;
        }
    }
    return packed(uvec3(clamp(sum+0.5,0.0,63.0)),RGB6Shift)|0xff000000u;
}

#endif
#ifndef SCANOUT_ENHANCED
void storeOrdinaryPair(uint plane,uint y,uint x,NativeLayerPair pair,uint mask,uint engine)
{
    uint index=OrdinaryLayer+(plane*49152u+y*256u+x)*3u;
    words[index]=NativeRGBA8(pair.First);
    words[index+1u]=NativeRGBA8(pair.Second);
    words[index+2u]=NativeLayerMetadata(pair,mask,e.blend,e.factors);
}

void storeOrdinaryLayers(uint plane,uint y,uint x,uint engine,bool rendering,bool centered)
{
    NativeLayerPair pair=NativeLayerPair(0u,0u,27u,27u);
    uint outside=0u, inside=0u;
    float coverage;
    bool usesOBJWindow=rendering && (e.display&32768u)!=0u;
    if (rendering) pair=collectLayers(y,engine,x,true,outside,coverage,centered,0);
    storeOrdinaryPair(plane,y,x,pair,outside,engine);
    inside=outside;
    if (usesOBJWindow) pair=collectLayers(y,engine,x,true,inside,coverage,centered,1);
    if ((src.hybrid&OrdinaryLayerRecording)!=0u) storeOrdinaryPair(plane+3u,y,x,pair,inside,engine);
    uint actual=usesOBJWindow ? windowPermissions(y,engine,x,centered,-1) : outside;
    bool affine=rendering && (e.stackOptions&HybridBitmapStack)!=0u && LayerTagMask(pair.First>>24u)==16u &&
        (mosaicObject(y,engine,x,centered).y&32u)!=0u;
    words[OrdinaryWindow+plane*49152u+y*256u+x]=uint(actual!=outside)|((actual&1u)<<1u)|((actual&32u)>>3u)|
        (affine ? 8u : 0u);
}

uint resolve3DRasterSample(int x,uint line,out float coverage)
{
    coverage=1.0;
    if (x<0 || x>=256) return 0u;
    Native3DProducts products=resolved3D.pixels[line*256u+uint(x)];
    coverage=float(products.visual>>24u)/255.0;
    uvec4 rgba=(uvec4(products.compositor)>>uvec4(0,8,16,24))&255u;
    return rgba.a!=0u ? packed(rgba.rgb>>2u,RGB6Shift)|((rgba.a>>3u)<<24u) : 0u;
}

uint resolvedCaptureScene(NativeLayerPair only2D,uint mask,uint y,uint engine,int x)
{
    float coverage;
    uint color=resolve3DRasterSample(x,row.y,coverage);
    return completeLayers(insert3D(only2D,mask,y,engine,color),mask,y,engine,coverage,src.resolve3D);
}

NativeLayerPair useResolvedCompanion(NativeLayerPair layers,uint mask,uint y,uint engine,uint x,bool centered)
{
    // A complete scene can return on the other engine as an identity
    // bitmap instead of a bitmap OBJ. Keep the same centered, resolved
    // source across the handoff. Native alpha and layer tests still win.
    if (e.layers==4u || e.layers==8u) {
        const uint layer=e.layers==4u ? 2u : 3u;
        BGRow b=e.bg[layer];
        if (b.type!=5u || (layers.First>>24u)!=e.layers || (e.cnt[layer]&64u)!=0u ||
            (b.size&65535u)!=256u || (b.size>>16u)<192u || (b.mapBase&131071u)!=0u ||
            b.x!=0 || b.y!=int(y*256u) || b.dx!=256 || b.dy!=0 || b.stepYX!=0 || b.stepYY!=256)
            return layers;
        const uint mapping=e.bgMap[y>>5u];
        if (mapping<=8u && bitCount(mapping)==1 && ((src.precisionCapture>>ResolvedCaptureBankShift)&mapping)!=0u) {
            uint pixel=words[ResolvedCapture+uint(findLSB(mapping))*49152u+y*256u+x];
            layers.First=(layers.First&0xff000000u)|(pixel&0x003f3f3fu);
        }
        return layers;
    }
    if (!centered || (e.layers&mask&16u)==0u || e.objCount==0u || (e.stackOptions&PrecisionCompanionOBJ)==0u)
        return layers;
    const uvec3 sprite=mosaicObject(y,engine,x,centered);
    if (sprite.z==0xffffffffu) return layers;
    // Preserve the chosen OBJ, its coverage, priority and material alpha.
    // Only replace its color, before applying the consuming screen's effects.
    const uint color=words[ResolvedCapture+sprite.z]&0x003f3f3fu;
    const uint key=LayerOrderKey(4u,sprite.y&3u);
    if (layers.FirstKey==key) layers.First=(layers.First&0xff000000u)|color;
    else if (layers.SecondKey==key) layers.Second=(layers.Second&0xff000000u)|color;
    return layers;
}

uint filterWindowedAffineInput(uint scene,NativeLayerPair pair,uint mask,uint y,uint engine,uint x)
{
    uint tag=pair.First>>24u;
    // The native pixel supplies window membership, layer order and effects.
    // Change only the colour of the winning affine layer before composition.
    if ((e.display&0xe000u)==0u || (tag!=4u && tag!=8u)) return scene;
    uint layer=tag==4u ? 2u : 3u;
    BGRow b=e.bg[layer];
    if (b.artwork==0xffffffffu) return scene;

    int step=int(b.artwork);
    ivec2 delta=ivec2(bitfieldExtract(step,0,11),bitfieldExtract(step,11,11));
    ivec2 deltaSlope=ivec2(bitfieldExtract(step,22,5),bitfieldExtract(step,27,5));
    ivec2 slope=ivec2(b.dx,b.dy);
    ivec2 origin=ivec2(b.x,b.y)+int(x)*slope;
    ivec2 vertical=delta+int(x)*deltaSlope;
    ivec2 size=ivec2(b.size&65535u,b.size>>16u);
    bool clampLayer=(e.cnt[layer]&8192u)==0u;
    uvec3 sum=uvec3(0u);
    uint count=0u;
    for (int i=1;i<=3;i+=2) for (int j=1;j<=3;j+=2) {
        // Two phases per axis in the current guest cell. The next row
        // contributes only coordinates, with no averaging across windows.
        ivec2 point=(origin+((4*i*slope+4*j*vertical+i*j*deltaSlope)>>4))>>8;
        if (clampLayer && (any(lessThan(point,ivec2(0))) || any(greaterThanEqual(point,size)))) return scene;
        uint color=backgroundTexel(y,engine,layer,b,point&(size-1),size);
        if (color>>24u==0u) continue;
        ++count;
        sum+=rgb6(color);
    }
    // Native coverage already chose this layer. Average only visible samples.
    // Keep the native colour if fewer than two taps support a replacement.
    if (count<2u) return scene;
    pair.First=packed((sum+count/2u)/count,RGB6Shift)|(tag<<24u);
    return completeLayers(pair,mask,y,engine,1.0,0u);
}

uint movieControl(uint y,uint engine,uint x,NativeLayerPair pair,uint mask,bool centered)
{
    if ((layerEffect(pair,mask,y,engine)&7u)!=0u) return 0u;
    uint tag=pair.First>>24u;
    if (e.movieLayer!=16u) return tag==e.movieLayer ? e.movieControl : 0u;
    uint address=mosaicObject(y,engine,x,centered).z;
    if (tag!=0xd0u || address==0xffffffffu || e.movieMap[address>>14u]!=(1u<<e.movieBank)) return 0u;
    uint offset=(address&0x1ffffu)-e.movieBase;
    return offset<e.movieHeight*512u && (offset&511u)==2u*x ? e.movieControl|(offset/512u+1u) : 0u;
}
#endif
uint captureWord(uint c) {
    return ((c>>1u)&31u)|((c>>4u)&992u)|((c>>7u)&31744u)|(c>>24u!=0u ? 32768u : 0u);
}
void main() {
    uint y=src.first+gl_WorkGroupID.y, pairX=gl_LocalInvocationID.x;
    for (uint engine=0u; engine<2u; ++engine) {
        for (uint k=0u; k<2u; ++k) {
            uint x=pairX*2u+k;
#ifdef SCANOUT_ARTWORK
            uvec3 behind=uvec3(0);
#ifdef SCANOUT_ARTWORK_SUPERSAMPLE
            objectRow[engine][x]=(e.stackOptions&AffineArtworkSupersample)!=0u ? uvec3(0) :
                sampleObjects(y,engine,x,false,ivec2(0),0u,behind);
#else
            objectRow[engine][x]=sampleObjects(y,engine,x,false,ivec2(0),0u,behind);
#endif
            objectBehind[engine][x]=behind;
#else
            objectRow[engine][x]=sampleObjects(y,engine,x,false);
#ifndef SCANOUT_ENHANCED
            uint options=CenteredSprites|((src.precisionCapture&15u)!=0u ? PrecisionCompanionOBJ : 0u);
            if ((e.stackOptions&options)!=0u)
                centeredObjectRow[engine][x]=sampleObjects(y,engine,x,true);
#endif
#endif
        }
    }
    barrier();
    uint auxWord=row.aux[pairX];
    uint captured=0u;
    uint mode=(row.captureControl>>29u)&3u;
#ifndef SCANOUT_ENHANCED
    // Mirror DisplayCaptureLayout::IsFullSceneA. Both LCD products need
    // the same opaque source. Never substitute this for the guest blend.
    bool fullA=mode==0u || (mode>=2u && (row.captureControl&(1u<<24u))==0u &&
        (row.captureControl&31u)>=16u && (row.captureControl&0x1f00u)==0u);
#endif
    for (uint k=0u;k<2u;k++) {
        uint x=2u*pairX+k;
        uint raw=0u;
#ifdef SCANOUT_NATIVE_LCD
        uint rawLCD=0u;
#endif
        int sx=int(x)+row.scroll;
        if (rasterState.available!=0u && row.rasterEnabled!=0u && sx>=0 && sx<256) {
            ivec2 sampleAt=ivec2(sx,row.y);
#ifdef SCANOUT_ENHANCED
            if (textureSize(raster,0).x==int(256u*src.scale))
                sampleAt=sampleAt*int(src.scale)+ivec2(subpixel());
#endif
            raw=texelFetch(raster,sampleAt,0).r;
#ifdef SCANOUT_NATIVE_LCD
            ivec2 lcdAt=textureSize(lcdRaster,0).x==256 ? ivec2(sx,row.y) : sampleAt;
            rawLCD=rasterState.independentLCD!=0u ? texelFetch(lcdRaster,lcdAt,0).r : raw;
#endif
        }
        uint captureColor=raw;
#ifndef SCANOUT_ENHANCED
        uint capturePrecisionColor=raw;
#endif
        for(uint engine=0u;engine<2u;engine++) {
            uint pixel=0xffffffffu;
#ifndef SCANOUT_ENHANCED
            uint unbright=0u, filteredInput=0u, sceneTag=32u;
            uint black=0u, white=0u, paneUnder=0u;
            uvec3 paneLayers=uvec3(0u);
            uvec3 metadata=uvec3(0);
            bool live=false, resolvedVisible=false;
            uint moviePixel=e.mode==2u ? e.movieControl : 0u;
            uint stackForeground=0u;
#else
            uint foreground=0xff000000u, base=foreground;
#ifdef SCANOUT_ARTWORK
            uint maskedScene=0u;
#endif
#endif
            bool captureEngine = engine==0u && (row.captureControl&(1u<<24u))==0u && mode!=1u && x<row.captureWidth;
            bool centeredLCD=false;
#ifndef SCANOUT_ENHANCED
            uint options=CenteredBackgrounds|CenteredSprites|((src.precisionCapture&15u)!=0u ? PrecisionCompanionOBJ : 0u);
            centeredLCD=e.mode==1u && (e.stackOptions&options)!=0u;
#endif
            if (e.mode==1u || captureEngine) {
                NativeLayerPair only2D=NativeLayerPair(0u,0u,26u,27u), pair=only2D;
                uint mask=0u;
                float backgroundCoverage=1.0;
                uint scene=e.layerOutput==1u ? 0xff000000u : 0xff3f3f3fu;
#ifdef SCANOUT_ARTWORK
                NativeLayerPair backgrounds=only2D;
                float underCoverage=1.0;
                TextArtworkUnderlay textUnder=TextArtworkUnderlay(only2D,4u,0u,1.0);
                // Collect the pre-OBJ operands once. Fractional sprite edges
                // need this same window and BG stack before inserting live 3D.
                bool fractionalOBJ=(e.stackOptions&AffineArtworkCoverage)!=0u && uintBitsToFloat(objectRow[engine][x].z)<1.0;
                // At a fractional boundary render the side containing the
                // background, even when the window hides rather than reveals it.
                int windowSide=-1;
                uint windowWeight=255u;
                if ((e.winMask&FilterOBJWindow)!=0u) {
                    uint alpha=objectRow[engine][x].y>>24u;
                    if (alpha!=0u && alpha!=255u &&
                        !InsideWindowRegion(x,e.winPos[0],e.winPos[1],e.winMask&7u) &&
                        !InsideWindowRegion(x,e.winPos[2],e.winPos[3],(e.winMask>>3u)&7u)) {
                        bool inverse=(e.winRegs&e.layers&15u)!=0u;
                        windowSide=inverse ? 0 : 1;
                        windowWeight=inverse ? 255u-alpha : alpha;
                    }
                }
                if (e.layerOutput==0u || fractionalOBJ) {
                    backgrounds=collectLayers(y,engine,x,false,mask,underCoverage,false,windowSide,textUnder);
                    if (e.layerOutput!=0u) textUnder.Layer=4u;
                }
#endif
                if (e.layerOutput==0u) {
#ifdef SCANOUT_ARTWORK
                    only2D=backgrounds;
                    backgroundCoverage=underCoverage;
                    insertObjects(only2D,backgroundCoverage,y,engine,x,mask,false);
#else
                    only2D=collectLayers(y,engine,x,true,mask,backgroundCoverage,centeredLCD&&!captureEngine,-1);
#endif
#ifdef SCANOUT_NATIVE_LCD
                    pair=insert3D(only2D,mask,y,engine,rawLCD);
                    scene=completeLayers(pair,mask,y,engine,1.0,0u);
                    if (captureEngine)
                        captureColor=rasterState.independentLCD!=0u ?
                            completeLayers(insert3D(only2D,mask,y,engine,raw),mask,y,engine,1.0,0u) : scene;
#else
                    pair=insert3D(only2D,mask,y,engine,raw);
                    scene=completeLayers(pair,mask,y,engine,1.0,0u);
                    if (captureEngine) captureColor=scene;
#endif
#ifndef SCANOUT_ENHANCED
                    if (centeredLCD && captureEngine) {
                        only2D=collectLayers(y,engine,x,true,mask,backgroundCoverage,true,-1);
                        pair=insert3D(only2D,mask,y,engine,raw);
                        scene=completeLayers(pair,mask,y,engine,1.0,0u);
                    }
                    if (captureEngine) capturePrecisionColor=scene;
                    if (captureEngine && (src.precisionCapture&ResolvedCaptureWrite)!=0u && fullA &&
                        ((row.captureControl>>18u)&15u)==12u && row.rasterEnabled!=0u &&
                        e.bg[0].type==6u && (e.layers&1u)!=0u)
                        words[ResolvedCapture+((row.captureControl>>16u)&3u)*49152u+row.y*256u+x]=
                            resolvedCaptureScene(only2D,mask,y,engine,sx);
                    if (captureEngine && (e.stackOptions&FilteredCaptureSource)!=0u) {
                        uint sourceA=scene;
                        if (src.resolve3D!=0u && row.rasterEnabled!=0u && e.bg[0].type==6u && (e.layers&1u)!=0u)
                            sourceA=resolvedCaptureScene(only2D,mask,y,engine,sx);
                        words[FilteredCaptureInput+y*256u+x]=brightnessBGRA(sourceA,0u)&0xfffcfcfcu;
                    }
#endif
                } else if (captureEngine) {
                    captureColor=scene;
#ifndef SCANOUT_ENHANCED
                    capturePrecisionColor=scene;
#endif
                }
                // In direct VRAM display mode the LCD below still comes
                // from the old bank. Preserve the hidden source-A UI for
                // its next presentation without altering captureColor.
                if (e.mode==1u || (e.stackOptions&CaptureEndpoints)!=0u) {
#ifdef SCANOUT_ENHANCED
                    uint debug=(e.stackOptions>>DiagnosticModeShift)&3u;
                    uint tag=pair.First>>24u;
                    bool affineOwner=LayerTagMask(tag)==16u && (mosaicObject(y,engine,x,false).y&32u)!=0u;
#ifdef SCANOUT_ARTWORK
                    if ((e.stackOptions&OrderedCoverage)!=0u && !captureEngine && e.layerOutput==0u) {
#ifdef SCANOUT_NATIVE_LCD
                        scene=resolveOrderedLayers(y,engine,x,mask,rawLCD,fractionalOBJ);
#else
                        scene=resolveOrderedLayers(y,engine,x,mask,raw,fractionalOBJ);
#endif
                    } else {
                    if (backgroundCoverage<1.0 && e.bg[0].type==6u && (mask&e.layers&1u)!=0u && (raw>>24u)!=0u) {
                        // A partially covered BG can be either side of a 3D
                        // blend. Resolve the uncovered endpoint without it,
                        // preserving the polygon's own alpha and target bits.
                        NativeLayerPair bare=NativeLayerPair(only2D.Second,0u,only2D.SecondKey,27u);
                        uint exposed=completeLayers(insert3D(bare,mask,y,engine,raw),mask,y,engine,1.0,0u);
                        scene=packed(uvec3(ResolvePresentationCoverage(ivec4(ivec3(rgb6(exposed)),0),
                            ivec4(ivec3(rgb6(scene)),0),backgroundCoverage).rgb),RGB6Shift)|0xff000000u;
                    } else
                        scene=resolveArtworkBackground(only2D,scene,backgroundCoverage,mask,y,engine);
#ifdef SCANOUT_ARTWORK_SUPERSAMPLE
                    if ((e.stackOptions&AffineArtworkSupersample)!=0u) {
                        uvec3 colors=uvec3(0);
                        // The background stays on the output grid. Resolve
                        // OAM order independently at the four sprite samples.
                        for (int sy=-1;sy<=1;sy+=2) for (int sx=-1;sx<=1;sx+=2) {
                            uvec3 behind;
                            ivec2 phase=ivec2(sx,sy);
                            uvec3 sprite=sampleObjects(y,engine,x,false,phase,0u,behind);
                            affineOwner=affineOwner || ((sprite.y&32u)!=0u && sprite.x!=0u &&
                                LayerOrderKey(4u,sprite.y&3u)<only2D.FirstKey);
                            colors+=rgb6(composeArtwork(only2D,1.0,mask,y,engine,x,phase,sprite,behind));
                        }
                        scene=packed((colors+2u)>>2u,RGB6Shift)|0xff000000u;
                    } else
#endif
                    if (fractionalOBJ &&
                        (LayerTagMask(tag)==16u || (e.stackOptions&(15u<<FractionalBackgroundShift))==0u)) {
                        NativeLayerPair under=insert3D(backgrounds,mask,y,engine,raw);
                        scene=composeArtwork(under,underCoverage,mask,y,engine,x,ivec2(0),objectRow[engine][x],objectBehind[engine][x]);
                    }
#ifndef OMIT_FRACTIONAL_TEXT
                    if (!captureEngine && textUnder.Layer<4u)
                        scene=resolveTextArtwork(textUnder,mask,y,engine,x,scene);
#endif
                    }
                    if (windowWeight<255u) {
                        uint backdrop=paletteColor(y,engine,0u,32u);
                        scene=packed(uvec3(ResolvePresentationCoverage(ivec4(ivec3(rgb6(backdrop)),0),
                            ivec4(ivec3(rgb6(scene)),0),float(windowWeight)/255.0).rgb),RGB6Shift)|0xff000000u;
                    }
                    if (src.maskedEdgeOffset!=0u && (e.stackOptions&MaskedEdgeArtwork)!=0u) {
                        uint owner=maskedArtworkOwners(y,engine,x,pair);
                        maskedScene=packed((rgb6(diagnosticScene(scene,tag,debug,false,false))<<2u).bgr,RGB6Shift)|(owner<<24u);
                    }
#endif
                    const bool filtered=(src.bgFilter!=0u && LayerTagMask(tag)<16u && LayerTagSpecial(tag)==0u) ||
                        (src.filterOBJ!=0u && LayerTagMask(tag)==16u && (objectRow[engine][x].y&32u)!=0u);
                    pixel=brightnessBGRA(diagnosticScene(scene,tag,debug,false,filtered),e.brightness);
                    if (src.foregroundOffset!=0u && e.layerOutput==0u) {
                        foreground=brightnessBGRA(scene,0u)&0xfffcfcfcu;
                        base=brightnessBGRA(completeLayers(only2D,mask,y,engine,1.0,0u),0u)&0xfffcfcfcu;
#ifdef SCANOUT_ARTWORK
                        // The Hybrid foreground companion consumes RGB only.
                        // Its spare alpha bits carry both silhouettes for the
                        // ordered Hybrid resolve, without touching LCD or capture data.
                        if ((e.stackOptions&ForegroundPaneMask)!=0u) {
                            uint owners=affineOwner ? 1u : 0u;
                            if (gl_WorkGroupID.x==0u && nativePaneAffineOwner(y,engine,x)) owners|=2u;
                            foreground=(foreground&0x00ffffffu)|(owners<<24u);
                        }
                        if ((e.stackOptions&LiveAffineOBJ)!=0u) {
                            // A later scanline can veto live presentation. Keep
                            // both normal RGB6 products intact. The two spare
                            // alpha bytes hold blue and coverage. The six low
                            // bits in each word carry red and green respectively.
                            uint art=LayerTagMask(tag)==16u && !affineOwner ? 0u : objectBehind[engine][x].x;
                            uvec2 rg=(uvec2(art,art>>8u)>>2u)&63u;
                            uvec2 extra=(rg&3u)|((rg&12u)<<6u)|((rg&48u)<<12u)|(uvec2(art>>16u,art>>24u)<<24u);
                            foreground=(foreground&0xfcfcfcu)|extra.x;
                            base=(base&0xfcfcfcu)|extra.y;
                        }
#endif
                        if ((e.stackOptions&CaptureEndpoints)!=0u) {
                            uint layer=(e.stackOptions>>CapturedBitmapLayerShift)&3u;
                            // The current enhanced pair is the exact reference
                            // for each subpixel, including transparent holes.
                            // Source-A-only blends still round through the
                            // selected capture policy before reaching either LCD.
                            uint exactColor=e.mode==2u && mode>=2u ?
                                blend555(captureColor,0u,16u,0u) : scene;
                            uint permissions=mask&63u;
                            if (e.mode==2u) {
                                // A window over a sprite border can switch unused
                                // BG permissions. Test masked text at its real
                                // coordinates, without modifying the native pair.
                                uint hidden=e.layers&~mask&0x0eu;
                                for (uint bg=1u;bg<4u && hidden!=0u;++bg) {
                                    uint bit=1u<<bg;
                                    if ((hidden&bit)==0u) continue;
                                    if (e.bg[bg].type>1u || background(y,engine,bg,x)!=0u) break;
                                    hidden&=~bit;
                                }
                                if (hidden==0u) permissions|=64u;
                            }
                            foreground=(brightnessBGRA(exactColor,0u)&0xffffffu)|(permissions<<24u);
                            if ((e.stackOptions&CaptureTileForeground)!=0u) {
                                // All UI is above BG0. Resolve the actual 3D
                                // sample against the backdrop, even in holes.
                                uint backdrop=paletteColor(y,engine,0u,32u);
                                NativeLayerPair under=NativeLayerPair(backdrop,0u,26u,27u);
                                base=completeLayers(insert3D(under,mask,y,engine,raw),mask,y,engine,1.0,0u)|0x80000000u;
                            } else {
                                // Mixed stacks require exact nonopaque coverage.
                                base=e.mode==2u ? ((raw>>24u)==31u ? raw : 0u) : background(y,engine,layer,x);
                            }
                        } else if ((e.stackOptions&HybridBitmapStack)!=0u) {
                            uint owner=affineOwner ? 0xff000000u : 0u;
                            // The ordinary pass will apply the bitmap material.
                            // Supply the actual second target, before that blend.
                            uint below=LayerTagMask(tag)==16u ? pair.Second : scene;
                            base=(brightnessBGRA(below,0u)&0x00fcfcfcu)|owner;
                        } else if ((e.stackOptions&CapturedOBJOverlay)!=0u) {
                            // Only the visible retained sprite covers the independently scaled UI.
                            base=only2D.First>>24u==0xd0u ? brightnessBGRA(scene,0u) : 0u;
                        } else if ((e.stackOptions&CapturedBitmapOverlay)!=0u) {
                            uint layer=(e.stackOptions>>CapturedBitmapLayerShift)&3u;
                            uint color=background(y,engine,layer,x);
                            // Brighten the retained BG (or exposed backdrop) independently
                            // of the native UI. Only master brightness follows the mix.
                            if (color>>24u==0u) color=paletteColor(y,engine,0u,32u);
                            NativeLayerPair under=NativeLayerPair(color,0u,26u,27u);
                            base=brightnessBGRA(completeLayers(under,mask,y,engine,1.0,0u),0u);
                        }
                    }
#else
                    pixel=brightnessBGRA(scene,e.brightness);
                    if (e.layerOutput==0u && e.movieLayer!=0u)
                        moviePixel=movieControl(y,engine,x,pair,mask,centeredLCD);
                    if (src.finalInput!=0u) {
                        if (e.layerOutput==0u && engine==1u && ((src.precisionCapture>>ResolvedCaptureBankShift)&15u)!=0u) {
                            pair=useResolvedCompanion(pair,mask,y,engine,x,centeredLCD);
                            scene=completeLayers(pair,mask,y,engine,1.0,0u);
                        }
                        if (src.resolve3D!=0u && engine==0u && row.rasterEnabled!=0u &&
                            e.layerOutput==0u && e.bg[0].type==6u && (e.layers&1u)!=0u) {
                            float coverage;
                            uint color=resolve3DRasterSample(sx,row.y,coverage);
                            pair=insert3D(only2D,mask,y,engine,color);
                            scene=completeLayers(pair,mask,y,engine,coverage,src.resolve3D);
                            if ((src.hybrid&1u)!=0u && row.y==y) {
                                live=true;
                                resolvedVisible=(color>>24u)!=0u;
                                // The CPU checks an opaque tiled pane, neutral layer effects
                                // and ordinary OBJ. Exclude only a winning affine sample.
                                uint secondLayer=LayerTagMask(pair.Second>>24u);
                                if ((e.stackOptions&ForegroundPaneMask)!=0u &&
                                    LayerTagMask(pair.First>>24u)==16u && (secondLayer&14u)!=0u &&
                                    (mosaicObject(y,engine,x,centeredLCD).y&32u)!=0u)
                                {
                                    paneUnder=brightnessBGRA(pair.Second,0u)|0xff000000u;
                                    NativeLayerPair exposed=NativeLayerPair(pair.Second,paletteColor(y,engine,0u,32u),pair.SecondKey,26u);
                                    paneLayers=uvec3(NativeRGBA8(exposed.First),NativeRGBA8(exposed.Second),
                                        NativeLayerMetadata(exposed,mask,e.blend,e.factors));
                                }
                                scanoutEndpoints(pair,LayerOrderKey(0u,e.cnt[0]&3u),mask,e.blend,e.factors,
                                    coverage,src.resolve3D,scene,black,white);
                                metadata=uvec3(NativeRGBA8(only2D.First),NativeRGBA8(only2D.Second),
                                    NativeLayerMetadata(only2D,mask,e.blend,e.factors));
                            }
                        }
                        if ((src.hybrid&2u)!=0u && e.layerOutput==0u) {
                            live=engine==0u && row.rasterEnabled!=0u && e.bg[0].type==6u && (e.layers&1u)!=0u && row.y==y;
                            metadata=uvec3(NativeRGBA8(only2D.First),NativeRGBA8(only2D.Second),
                                NativeLayerMetadata(only2D,mask,e.blend,e.factors));
                            if ((src.hybrid&4u)!=0u)
                                stackForeground=NativeForegroundRGBA(completeLayers(only2D,mask,y,engine,1.0,0u),only2D.First>>24u);
                        }
                        if ((e.stackOptions&CaptureTileForeground)!=0u) {
                            // Filter colour and uncovered area independently
                            // of raster coverage. The underlay owns the backdrop.
                            bool covered=only2D.FirstKey!=26u;
                            black=covered ? only2D.First : 0u;
                            white=covered ? 0u : 0x003f3f3fu;
                        } else if ((e.stackOptions&CaptureEndpoints)!=0u) {
                            // Only the two visible winners matter. A hidden
                            // capture is a constant operator, not an underlay.
                            uint layer=(e.stackOptions>>CapturedBitmapLayerShift)&3u;
                            uint key=LayerOrderKey(layer,e.cnt[layer]&3u);
                            // Native coverage may miss a triangle covered by
                            // the enhanced sample. Evaluate the operator for
                            // an opaque input even there. Transparent samples
                            // use the exact enhanced composition instead.
                            NativeLayerPair probe=pair;
                            if ((mask&(1u<<layer))!=0u && pair.FirstKey!=key && pair.SecondKey!=key) {
                                uint opaque=e.mode==2u ? (64u|31u)<<24u : 1u<<(24u+layer);
                                probe=InsertNativeLayer(pair,opaque,layer,e.cnt[layer]&3u);
                            }
                            bool first=probe.FirstKey==key;
                            bool second=probe.SecondKey==key;
                            black=scene;
                            white=0u;
                            if (first || second) {
                                uint effect=layerEffect(probe,mask,y,engine);
                                if (first) probe.First&=0xff000000u;
                                else probe.Second&=0xff000000u;
                                black=applyEffect(probe.First,probe.Second,effect);
                                if ((effect&7u)==1u) {
                                    // Evaluate white - black algebraically.
                                    // applyEffect(white) could saturate first.
                                    uint weight=(effect>>(first ? 8u : 16u))&31u;
                                    white=packed(uvec3((63u*weight+8u)>>4u),RGB6Shift);
                                } else if (first && (effect&7u)==4u) {
                                    // Only opaque enhanced samples consume this gain.
                                    white=0x003f3f3fu;
                                } else if (first) {
                                    uint full=applyEffect(probe.First|0x003f3f3fu,probe.Second,effect);
                                    white=packed(rgb6(full)-rgb6(black),RGB6Shift);
                                }
                            }
                        } else if ((e.stackOptions&CapturedOBJOverlay)!=0u) {
                            uint uiMask;
                            NativeLayerPair ui=collectLayers(y,engine,x,false,uiMask);
                            uint color=completeLayers(ui,uiMask,y,engine,1.0,0u);
                            stackForeground=((color&0x003f3f3fu)<<2u)|0xff000000u;
                        } else if ((e.stackOptions&CapturedBitmapOverlay)!=0u) {
                            uint layer=(e.stackOptions>>CapturedBitmapLayerShift)&3u;
                            uint tag=only2D.First>>24u;
                            stackForeground=tag==(1u<<layer) ? 0u : NativeForegroundRGBA(scene,tag);
                        }
                        const uint filterInput=(src.finalInput&WindowedAffineFilterInput)!=0u ?
                            filterWindowedAffineInput(scene,pair,mask,y,engine,x) : scene;
                        filteredInput=brightnessBGRA(filterInput,0u);
                        unbright=brightnessBGRA(scene,0u);
                        sceneTag=pair.First>>24u;
                    }
#endif
                }
            }
            if (e.mode==2u || e.mode==3u) {
                uint c=auxWord>>(16u*k);
                c=unpack555(c);
#ifdef SCANOUT_ENHANCED
                if ((row.enhancedAux&4u)==0u) c=feedbackSample(0u,row.enhancedAux,y,x,c);
                else {
                    // Direct LCD only. Bits 0..1 are complete halves, bit 2
                    // selects display history. Each 14-bit pair counts clean
                    // pixels at the left and right of an edited half-row.
                    uint halfIndex=x>>7u;
                    uint span=row.enhancedAux>>(3u+14u*halfIndex);
                    uint localX=x&127u;
                    if ((row.enhancedAux&(1u<<halfIndex))!=0u ||
                        localX<(span&127u) || 127u-localX<((span>>7u)&127u)) {
                        uvec2 p=uvec2(x,y)*src.scale+subpixel();
                        uint lcd=src.feedback[p.y*256u*src.scale+p.x];
                        c=packed(((uvec3(lcd)>>RGB6Shift)&255u).bgr>>2u,RGB6Shift);
                    }
                }
#else
                // Neighbouring filter taps can cross a graphics/VRAM/FIFO
                // switch. Keep all three inputs in the same pre-master space.
                filteredInput=brightnessBGRA(c,0u);
                unbright=filteredInput;
#endif
                pixel=brightnessBGRA(c,e.brightness);
            }
            if (e.mode==4u) pixel=0xff000000u;
            uint screen=engine^row.mainLCD;
#ifdef SCANOUT_ENHANCED
            uvec2 pos=uvec2(x,y)*src.scale+subpixel();
            uint width=256u*src.scale;
            words[((src.slot*2u+screen)*192u*src.scale+pos.y)*width+pos.x]=pixel;
#ifdef SCANOUT_ARTWORK
            if (src.maskedEdgeOffset!=0u && (e.stackOptions&MaskedEdgeArtwork)!=0u)
                words[src.maskedEdgeOffset+(screen*192u*src.scale+pos.y)*width+pos.x]=maskedScene;
#endif
            if (src.foregroundOffset!=0u) {
                uint posInPair=(screen*192u*src.scale+pos.y)*width+pos.x;
                words[src.foregroundOffset+posInPair]=foreground;
                words[src.foregroundOffset+2u*49152u*src.scale*src.scale+posInPair]=base;
            }
#else
            words[(src.slot*2u+screen)*49152u+y*256u+x]=pixel;
            if ((src.hybrid&OrdinaryLayerRecording)!=0u ||
                ((src.hybrid&BitmapStackRecording)!=0u && (e.stackOptions&HybridBitmapStack)!=0u)) {
                bool valid=row.y==y && e.layerOutput==0u;
                storeOrdinaryLayers(screen,y,x,engine,valid&&e.mode==1u,centeredLCD);
                if (engine==0u && (src.hybrid&OrdinaryLayerRecording)!=0u)
                    storeOrdinaryLayers(2u,y,x,engine,valid&&captureEngine,false);
            }
            if (src.movieMask!=0u)
                words[MovieMaskOffset+(screen*192u+y)*256u+x]=moviePixel;
            if (src.finalInput!=0u) {
                const bool unbrightened=e.mode>=1u && e.mode<=3u;
                uint finalColor=unbrightened ? filteredInput : pixel;
                const uint debug=(e.stackOptions>>DiagnosticModeShift)&3u;
                if (debug!=0u && e.mode==1u && e.layerOutput==0u) {
                    // unbright contains the resolved native scene. Keep
                    // lighting separate until after the chosen final filter.
                    uvec3 rgb=((uvec3(unbright)>>RGB6Shift)&255u).bgr>>2u;
                    finalColor=brightnessBGRA(diagnosticScene(packed(rgb,RGB6Shift),sceneTag,debug,live,false),0u);
                }
                words[FinalInputOffset+(src.slot*2u+screen)*49152u+y*256u+x]=finalColor&0xfffcfcfcu;
                if (x==0u) {
                    uint ctrl=unbrightened ? e.brightness|0x04000000u : 0u;
                    if ((e.brightness&31u)==0u || (e.brightness&0xc000u)==0u) ctrl|=0x01000000u;
                    words[FinalControlOffset+(screen*192u+y)*4u+1u]=ctrl;
                    words[FinalControlOffset+(screen*192u+y)*4u+2u]=uint(row.scroll);
                    words[FinalControlOffset+(screen*192u+y)*4u+3u]=((e.stackOptions>>CapturedBitmapHalvesShift)&3u)|
                        ((e.stackOptions&CaptureEndpoints)!=0u ? CaptureEndpointsControl : 0u)|
                        ((e.stackOptions&CapturedOBJOverlay)!=0u ? CapturedOBJOverlayControl : 0u)|
                        (engine!=0u ? CaptureOverlayEngineB : 0u)|
                        // The previous-frame reader is an isolated BG. Carry
                        // its selected layer effect separately from master.
                        ((e.layers&e.blend&15u)!=0u && (e.blend&128u)!=0u ?
                            (((e.blend>>6u)&3u)<<8u)|((e.factors>>16u)<<16u) : 0u);
                }
                if (src.hybrid!=0u) {
                    uint i=(screen*192u+y)*256u+x;
                    bool probes=live || (e.stackOptions&CaptureEndpoints)!=0u;
                    uint blackPixel=(probes ? brightnessBGRA(black,0u) : unbrightened ? unbright : pixel)&0xfffcfcfcu;
                    words[HybridBlack+i]=blackPixel;
                    uint whitePixel=probes ? brightnessBGRA(white,0u)&0xfffcfcfcu : blackPixel;
                    words[HybridWhite+i]=whitePixel;
                    // An all-row decision is made only after scanout. Keep
                    // guest data, normal fallback and layer metadata untouched.
                    if ((src.hybrid&1u)!=0u) {
                        words[PaneInput+i]=(paneUnder!=0u ? paneUnder : finalColor)&0xfffcfcfcu;
                        for (uint j=0u;j<3u;++j)
                            words[PaneMetadata+i*3u+j]=paneUnder!=0u ? paneLayers[j] : metadata[j];
                    }
                    if (live && (src.hybrid&1u)!=0u) {
                        uint k=y*256u+x;
                        words[PaneBlack+k]=paneUnder!=0u ? (paneUnder&0xfffcfcfcu) : blackPixel;
                        words[PaneWhite+k]=paneUnder!=0u ? (paneUnder&0xfffcfcfcu) : whitePixel;
                    }
                    if (live && captureEngine && (src.hybrid&LiveEndpointRecording)!=0u) {
                        // A sprite-free probe pair prevents the filter from
                        // spreading the original jagged silhouette past its edge.
                        if ((e.stackOptions&LiveAffineOBJ)!=0u && (mosaicObject(y,engine,x,centeredLCD).y&32u)!=0u) {
                            uint background=paletteColor(y,engine,0u,32u);
                            blackPixel=resolvedVisible ? 0xff000000u : brightnessBGRA(background,0u)&0xfffcfcfcu;
                            whitePixel=resolvedVisible ? 0xfffcfcfcu : blackPixel;
                        }
                        words[LiveBlack+y*256u+x]=blackPixel;
                        words[LiveWhite+y*256u+x]=whitePixel;
                    }
                    // Reuse the main engine's live probe workspace when it
                    // displays a captured background with ordinary foreground.
                    if (engine==0u && !live && (e.stackOptions&CapturedBitmapOverlay)!=0u &&
                        (e.stackOptions&CapturedOBJOverlay)==0u) {
                        uint ui=unbright&0xfffcfcfcu;
                        words[LiveBlack+y*256u+x]=stackForeground!=0u ? ui : 0xff000000u;
                        words[LiveWhite+y*256u+x]=stackForeground!=0u ? ui : 0xfffcfcfcu;
                    }
                    for (uint j=0u;j<3u;++j) words[HybridMetadata+i*3u+j]=metadata[j];
                    if ((src.hybrid&CaptureOverlayRecording)!=0u)
                        words[NativeForegroundOffset+(engine*192u+y)*256u+x]=stackForeground;
                    else if ((src.hybrid&4u)!=0u)
                        words[NativeForegroundOffset+i]=stackForeground;
                    if (x==0u) {
                        uint index=HybridRows+(screen*192u+y)*4u;
                        words[index]=uint(live)|(e.mode==1u && e.layerOutput==0u ? 2u : 0u)|e.stackOptions;
                        words[index+1u]=(e.cnt[0]&3u)|((e.cnt[1]&3u)<<2u)|((e.cnt[2]&3u)<<4u)|((e.cnt[3]&3u)<<6u);
                        words[index+2u]=e.blend;
                        words[index+3u]=e.factors;
                    }
                }
            }
#endif
        }
        if (x<row.captureWidth) {
#ifdef SCANOUT_ENHANCED
            if (src.retain!=0u) {
                uint b=(row.sourceB[pairX]>>(16u*k))&65535u;
                b=feedbackSample(1u,row.enhancedB,y,x,unpack555(b));
                uint result=captureColor;
                if (mode==1u) result=b;
                else if (mode>=2u) result=blend555(captureColor,b,min(row.captureControl&31u,16u),
                    min((row.captureControl>>8u)&31u,16u));
                uint word=196608u+(row.captureOffset-196608u)*2u+x;
                words[word*src.scale*src.scale+gl_WorkGroupID.x]=result;
            }
#else
            uint b=(row.sourceB[pairX]>>(16u*k))&65535u;
            uint result;
            if (fullA && (src.precisionCapture&PrecisionCaptureEnabled)!=0u && ((row.captureControl>>18u)&15u)==12u)
                words[NativeCapturePrecision+(row.captureOffset-196608u)*2u+x]=capturePrecisionColor;
            if (mode==0u) result=captureWord(captureColor);
            else if (mode==1u) result=b;
            else result=captureWord(blend555(captureColor,unpack555(b),min(row.captureControl&31u,16u),
                                            min((row.captureControl>>8u)&31u,16u)));
            captured |= result<<(16u*k);
#endif
        }
    }
#ifndef SCANOUT_ENHANCED
    if (pairX*2u<row.captureWidth) words[row.captureOffset+pairX]=captured;
#endif
}
)")))));
    return IsCachedScanout(program) ?
        WithResolvedOrdinaryOBJ(WithVulkanResolvedOBJFetch(std::move(source))) : source;
}
}
