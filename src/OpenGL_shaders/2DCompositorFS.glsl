#version 140
// SHARED_LAYER_COMPOSITION_RULES

uniform sampler2D BGLayerTex[4];
uniform sampler2D EnhancedBGLayerTex[4];
uniform sampler2D BGLayerMetaTex[4];
uniform sampler2D Direct3DCoverageTex;
uniform sampler2DArray OBJLayerTex;
uniform sampler2DArray XBRZPresentationOBJLayerTex;
uniform sampler2DArray Capture128Tex;
uniform sampler2DArray Capture256Tex;
// SHARED_PIXEL_CENTER_SAMPLING
#define uVRAMMask uSpriteVRAMMask
// CACHED_OBJ_ARTWORK
#undef uVRAMMask
uniform bool uPresentationContourPremultiplied;

struct sBGConfig
{
    ivec2 Size;
    int Type;
    int PalOffset;
    int TileOffset;
    int MapOffset;
    bool Clamp;
};

layout(std140) uniform ubBGConfig
{
    int uVRAMMask;
    sBGConfig uBGConfig[4];
};

struct sScanline
{
    ivec4 BGOffset[4];
    ivec4 BGRotscale[2];
    int BackColor;
    uint WinRegs;
    int WinMask;
    ivec4 WinPos;
    bvec4 BGMosaicEnable;
    ivec4 MosaicSize;
    ivec4 BGPrio;
    bool EnableOBJ;
    bool Enable3D;
    int BlendCnt;
    int BlendEffect;
    ivec3 BlendCoef;
};

layout(std140) uniform ubScanlineConfig
{
    sScanline uScanline[192];
};

layout(std140) uniform ubCompositorConfig
{
    ivec4 uBGPrio;
    bool uEnableOBJ;
    bool uEnable3D;
    int uBlendCnt;
    int uBlendEffect;
    ivec3 uBlendCoef;
};

uniform bool uForceOBJDisabled;

ivec4 gBGPrio;
bool gEnableOBJ;
bool gEnable3D;
int gBlendCnt;
bool gWindowedSpriteBlend;
int gBlendEffect;
ivec3 gBlendCoef;

uniform int uScaleFactor;
// Ordinary draws still use DS windows, mosaic, captures and hardware blend state.
// Only the screen-scaling paths batch per-line blend changes or probe endpoints.
#ifdef STANDARD_COMPOSITOR
const bool uUseScanlineCompositorState = false;
const bool uUseScanlineBlendState = false;
const uvec4 uIsolatedAffine = uvec4(0u);
const ivec3 uOrdinaryUnderlay = ivec3(0);
const int uLayerFilterMode = 0;
const bool uLayerFilterNoWrap = false;
const bool uAffineSourceEnhancementOnly = false;
const int uEnhancedBGMask = 0;
const bool uSplit3DSemantics = false;
const bool uSharpenSplit3DCoverage = false;
const bool uUseEnhancedOBJPresentationCoverage = false;
const bool uUseXBRZPresentationContour = false;
const bool uBilinearAffineBGPresentation = false;
const bool uWindowedAffineFilterInput = false;
const int uExplicitAlphaReconstruction = -1;
const bool uExplicitLinearRGB = false;
const int uEnhancedBGCoverageMask = 0;
const int uReconstructedBGCandidateMask = 0;
const int uAffineConstantBackdropProofMask = 0;
const int uDirect3DEndpointMode = 0;
#else
uniform bool uUseScanlineCompositorState;
uniform bool uUseScanlineBlendState;
uniform uvec4 uIsolatedAffine;
uniform ivec3 uOrdinaryUnderlay; // available, point RGB, point alpha
uniform int uLayerFilterMode;
uniform bool uLayerFilterNoWrap;
uniform bool uAffineSourceEnhancementOnly;
uniform int uEnhancedBGMask;
uniform bool uSplit3DSemantics;
uniform bool uSharpenSplit3DCoverage;
uniform bool uUseEnhancedOBJPresentationCoverage;
uniform bool uUseXBRZPresentationContour;
uniform bool uBilinearAffineBGPresentation;
uniform bool uWindowedAffineFilterInput;
uniform int uWindowBackground;
uniform int uExplicitAlphaReconstruction = -1;
uniform bool uExplicitLinearRGB;
uniform int uEnhancedBGCoverageMask;
uniform int uReconstructedBGCandidateMask;
uniform int uAffineConstantBackdropProofMask;
// Strict operand reconstruction probes the completed compositor with a
// geometry-independent Direct3D state. 0 keeps the bound texture, 1 removes
// Direct3D, 2 supplies opaque black, and 3 supplies opaque white.
// Modes 4 and 5 probe a sole captured BG2/BG3 instead, with scanline state.
uniform int uDirect3DEndpointMode;
#endif

uniform sampler2D OrdinaryPresentationTex;
uniform sampler2DArray NativeOrdinaryOBJLayerTex;
#define RESOLVED_OBJ_LIBRARY
#define PRESENTATION_SCALE (textureSize(OrdinaryPresentationTex, 0).x / 256)
#define uPointRGB (uOrdinaryUnderlay.y != 0)
#define uPointAlpha (uOrdinaryUnderlay.z != 0)
// SHARED_RESOLVED_ORDINARY_OBJ

uniform bool uOBJNativeResolution;
// 0 = normal output, 1 = source-path tint, 2 = semantic selector with
// presentation coverage blended between the selected owner and its underlay.
uniform int uDebugTintBySource;
smooth in vec4 fTexcoord;

out vec4 oColor;
out vec4 oPresentation;
out vec4 oPresentationUnderlay;
// Diagnostic MRTs are attached only while overlap debug views are active.
out vec4 oOverlapSemantic;
out vec4 oOverlapUnderlay;
out vec4 oOverlapDecisions;

int MosaicX = 0;

const int LayerFilter_Nearest = 0;
const int LayerFilter_Spline36 = 1;

const int DebugPath_Backdrop = 0;
const int DebugPath_FilteredBG = 1;
const int DebugPath_UnfilteredBG = 2;
const int DebugPath_CaptureBG = 3;
const int DebugPath_OBJ = 4;
const int DebugPath_Direct3D = 5;
const int DebugPath_FilteredOBJ = 6;

ivec2 OBJTexCoordFromNative(ivec2 coord)
{
    return uOBJNativeResolution ? coord : coord * uScaleFactor;
}

ivec2 OBJTexCoordFromOutput(ivec2 coord)
{
    return uOBJNativeResolution ? ivec2(fTexcoord.xy) : coord;
}

ivec3 ConvertColor(int col)
{
    ivec3 ret;
    ret.r = (col & 0x1F) << 1;
    ret.g = ((col & 0x3E0) >> 4) | (col >> 15);
    ret.b = (col & 0x7C00) >> 9;
    return ret;
}

vec4 BG0Fetch(vec2 coord)
{
    if (gEnable3D)
    {
        if (uDirect3DEndpointMode == 1)
            return vec4(0.0);
        if (uDirect3DEndpointMode == 2)
            return vec4(0.0, 0.0, 0.0, 1.0);
        if (uDirect3DEndpointMode == 3)
            return vec4(1.0);
    }
    return texture(BGLayerTex[0], coord);
}

vec4 BG1Fetch(vec2 coord)
{
    return texture(BGLayerTex[1], coord);
}

vec4 BG2Fetch(vec2 coord)
{
    return texture(BGLayerTex[2], coord);
}

vec4 BG3Fetch(vec2 coord)
{
    return texture(BGLayerTex[3], coord);
}

vec3 DebugTintColor(int sourceMask, int specialType)
{
    return DiagnosticLayerColor(sourceMask, specialType);
}

vec3 DebugPathTint(int sourceMask, int specialType, int sourcePath)
{
    return DiagnosticSourceColor(sourceMask, specialType,
        sourcePath == DebugPath_FilteredBG || sourcePath == DebugPath_FilteredOBJ,
        sourcePath == DebugPath_CaptureBG);
}

bool ShouldFilterBGLayer(int bg)
{
    if (uLayerFilterMode != LayerFilter_Spline36)
        return false;
    if (!uAffineSourceEnhancementOnly)
        return true;

    int type = uBGConfig[bg].Type;
    return (type >= 2 && type <= 5) ||
           ((uEnhancedBGMask & (1 << bg)) != 0 &&
            (type == 0 || type == 1));
}

bool ShouldUseEnhancedBGLayer(int bg)
{
    int type = uBGConfig[bg].Type;
    return (uEnhancedBGMask & (1 << bg)) != 0 &&
           (type >= 0 && type <= 5) &&
           uLayerFilterMode != LayerFilter_Spline36;
}

bool UseEnhancedTextBGPresentation(int bg)
{
    int type = uBGConfig[bg].Type;
    return (uEnhancedBGCoverageMask & (1 << bg)) != 0 &&
           (ShouldUseEnhancedBGLayer(bg) || ShouldFilterBGLayer(bg)) &&
           (type == 0 || type == 1);
}

bool UseReconstructedBGCandidate(int bg)
{
    int type = uBGConfig[bg].Type;
    return (uReconstructedBGCandidateMask & (1 << bg)) != 0 &&
           ShouldUseEnhancedBGLayer(bg) &&
           (type == 0 || type == 1);
}

bool UseAnyEnhancedTextBGPresentation(int bg)
{
    return UseEnhancedTextBGPresentation(bg) ||
           UseReconstructedBGCandidate(bg);
}

bool UseBilinearAffineBGPresentation(int bg)
{
    int type = uBGConfig[bg].Type;
    return uBilinearAffineBGPresentation &&
           (gEnable3D || BGReconstructionEffectsCompatible(uint(gBlendCnt),uint(bg),
               (uAffineConstantBackdropProofMask & (1 << bg)) != 0)) &&
           (type >= 2 && type <= 5) &&
           (ShouldFilterBGLayer(bg) || ShouldUseEnhancedBGLayer(bg));
}

ivec4 ApplyBrightnessEffect(ivec4 color, int effect, int evy)
{
    if (effect == 2)
        return color + ((((0x3F - color) * evy) + 0x8) >> 4);
    if (effect == 3)
        return color - (((color * evy) + 0x7) >> 4);
    return color;
}

// A sprite wins ties with a background. The backdrop is below all four priorities.
int BackgroundPriority(int mask)
{
    if (mask == (1 << 5)) return 4;
    int bg = mask == 1 ? 0 : mask == 2 ? 1 : mask == 4 ? 2 : 3;
    return gBGPrio[bg];
}

bool SupportsPresentationOBJMaterial(int specialType)
{
    if (specialType == 2)
        return true;
    if (specialType == 1)
        return gBlendEffect == 0;
    if (specialType != 0)
        return false;

    // A normal OBJ only inherits BLDCNT's selected operation when OBJ is a
    // Target 1. Zero-strength brightness is also an identity operation. Do
    // not reject presentation coverage merely because the scanline selected
    // a nominal effect that cannot change this candidate.
    bool objIsTarget1 = (gBlendCnt & (1 << 4)) != 0;
    bool supportedBrightness =
        gBlendEffect == 2 || gBlendEffect == 3;
    return !objIsTarget1 || gBlendEffect == 0 || supportedBrightness || gWindowedSpriteBlend;
}

ivec4 CompletePresentationOBJForeground(ivec4 foreground,
                                        int presentationSpecialType,
                                        ivec4 underlay,
                                        int underlayMask,
                                        bool effectsEnabled)
{
    if (presentationSpecialType != 0 &&
        (gBlendCnt & (underlayMask << 8)) != 0)
    {
        // Resolve forced EVA/EVB or authored bitmap alpha against the actual
        // second target before applying geometric edge coverage.
        int eva = presentationSpecialType == 1 ? gBlendCoef[0] : clamp(foreground.a, 0, 16);
        int evb = presentationSpecialType == 1 ? gBlendCoef[1] : 16 - eva;
        return min(((foreground * eva) + (underlay * evb) + 0x8) >> 4,
                   0x3F);
    }

    bool objIsTarget1 = (gBlendCnt & (1 << 4)) != 0;
    if (presentationSpecialType == 0 && effectsEnabled && objIsTarget1 && gWindowedSpriteBlend &&
        (gBlendCnt & (underlayMask << 8)) != 0)
        return min(((foreground * gBlendCoef[0]) + (underlay * gBlendCoef[1]) + 8) >> 4, 63);
    if (effectsEnabled && objIsTarget1 &&
        (gBlendEffect == 2 || gBlendEffect == 3))
    {
        return ApplyBrightnessEffect(foreground, gBlendEffect,
                                     gBlendCoef[2]);
    }
    return foreground;
}

ivec4 ResolveExposedWinner(ivec4 color, int colorMask, int specialType,
                           ivec4 underlay, int underlayMask,
                           bool effectsEnabled)
{
    int target2Mask = underlayMask << 8;
    if (specialType != 0 && (gBlendCnt & target2Mask) != 0)
    {
        if (specialType == 1)
        {
            // Direct3D material alpha uses five-bit coefficients.
            int eva = (color.a & 0x1F) + 1;
            int evb = 32 - eva;
            return min(((color * eva) + (underlay * evb) + 0x10) >> 5,
                       0x3F);
        }

        int eva = specialType == 2 ? gBlendCoef[0] : color.a;
        int evb = specialType == 2 ? gBlendCoef[1] : 16 - eva;
        return min(((color * eva) + (underlay * evb) + 0x8) >> 4,
                   0x3F);
    }

    if (!effectsEnabled || (gBlendCnt & colorMask) == 0)
        return color;

    if (gBlendEffect == 1)
    {
        if ((gBlendCnt & target2Mask) == 0)
            return color;
        return min(((color * gBlendCoef[0]) +
                    (underlay * gBlendCoef[1]) + 0x8) >> 4,
                   0x3F);
    }

    return ApplyBrightnessEffect(color, gBlendEffect, gBlendCoef[2]);
}

bool UseAffineConstantBackdropUnderlay(int bg)
{
    return UseBilinearAffineBGPresentation(bg) &&
           (uAffineConstantBackdropProofMask & (1 << bg)) != 0;
}

bool UseOpaqueTextUnderlay(int bg)
{
    return uBGConfig[bg].Type <= 1 &&
           (uAffineConstantBackdropProofMask & (1 << bg)) != 0;
}

ivec4 ResolveOrdinaryUnderAffine(ivec2 coord, int frontKey, ivec4 background,
                                 ivec4 rawBG, int bgMask, bool effectsEnabled)
{
    int index = frontKey & 127;
    if ((uIsolatedAffine[index >> 5] & (1u << (index & 31))) == 0u)
        return background;

    ivec2 native = coord / uScaleFactor;
    vec4 color = texelFetch(NativeOrdinaryOBJLayerTex, ivec3(native, 0), 0);
    vec4 flags = texelFetch(NativeOrdinaryOBJLayerTex, ivec3(native, 1), 0);
    vec4 coverage = texelFetch(NativeOrdinaryOBJLayerTex, ivec3(native, 2), 0);
    MergeResolvedOrdinaryOBJ(coord, color, flags, coverage);
    if (color.a <= 0.0 || coverage.r <= 0.0)
        return background;

    int priority = int(flags.a * 255.0 + 0.5);
    int order = int(coverage.b * 255.0 + 0.5);
    if (priority * 128 + order <= frontKey || priority > BackgroundPriority(bgMask))
        return background;

    int mode = int(flags.r * 255.0 + 0.5);
    ivec4 material = ivec4(color * 255.0) >> ivec4(2, 2, 2, 3);
    material = ResolveExposedWinner(material, 16, mode == 0 ? 0 : (mode == 1 ? 2 : 3),
                                    rawBG, bgMask, effectsEnabled);
    return ResolvePresentationCoverage(background, material, coverage.r);
}

#ifndef STANDARD_COMPOSITOR
// AFFINE_OBJ_STACK
#endif

int BGDebugPath(int bg, bool direct3D, bool capture)
{
    if (direct3D)
        return DebugPath_Direct3D;
    if (capture)
        return DebugPath_CaptureBG;
    if (ShouldFilterBGLayer(bg) || ShouldUseEnhancedBGLayer(bg))
        return DebugPath_FilteredBG;
    return DebugPath_UnfilteredBG;
}

int LayerDebugPath(int bg)
{
    if (bg == 0)
        return BGDebugPath(0, gEnable3D, false);
    if (bg == 1)
        return BGDebugPath(1, false, false);
    if (bg == 2)
        return BGDebugPath(2, false, uBGConfig[2].Type >= 7);
    return BGDebugPath(3, false, uBGConfig[3].Type >= 7);
}

// SHARED_BG_SOURCE_SPLINE36

vec4 FetchLayerEnhanced(sampler2D source, sampler2D enhancedSource,
                         vec2 bgpos, ivec2 texSize, bool clampLayer,
                         bool presentationCoverage,
                         bool enhancedCoverage,
                         bool constrainEnhancedCoverage,
                         bool precomposeBackdrop, vec3 backdropColor)
{
    vec2 normalizedCoord = bgpos / vec2(texSize);
    vec4 nearestColor = texture(source, normalizedCoord);
    // A proven constant-backdrop product is already an opaque reconstruction
    // of the visible affine source.  Its boundary is therefore an RGB edge,
    // not an alpha edge.  When the bilinear presentation experiment is
    // requested, filter that completed RGB during affine placement instead of
    // applying native coverage a second time over its baked-in backdrop.
    vec4 enhancedColor = presentationCoverage && precomposeBackdrop
        ? FetchEnhancedLayerBilinear(enhancedSource, normalizedCoord,
                                     clampLayer)
        : texture(enhancedSource, normalizedCoord);
    if (uExplicitAlphaReconstruction >= 0)
    {
        // Map wrapping and filter-tap wrapping are separate. The native
        // sampler repeats the sample center for scrolling/affine maps even
        // when the reconstruction filter must not cross the sheet boundary.
        // Normalize before resolving taps, or out-of-range map positions
        // clamp to a single edge row/column and stretch it across the screen.
        if (!clampLayer)
            normalizedCoord = fract(normalizedCoord);
        vec4 linearColor = FetchEnhancedLayerBilinear(enhancedSource, normalizedCoord, clampLayer);
        vec4 pointColor = texelFetch(enhancedSource, ResolveEnhancedLayerTexel(
            ivec2(floor(normalizedCoord * vec2(textureSize(enhancedSource, 0)))),
            textureSize(enhancedSource, 0), clampLayer), 0);
        if (clampLayer)
            pointColor.a *= FetchLayerDomainTexel(
                ivec2(floor(normalizedCoord * vec2(textureSize(enhancedSource, 0)))),
                textureSize(enhancedSource, 0), true);
        enhancedColor.rgb = uExplicitLinearRGB ? linearColor.rgb : pointColor.rgb;
        enhancedColor.a = (uExplicitAlphaReconstruction == 0 || uExplicitAlphaReconstruction == 4)
            ? pointColor.a : linearColor.a;
        enhancedCoverage = enhancedCoverage || presentationCoverage;
    }
    float reconstructedCoverage = constrainEnhancedCoverage
        ? ConstrainReconstructedCoverage(source, bgpos, texSize, clampLayer,
                                         enhancedColor.a)
        : enhancedColor.a;
    float artCoverage = enhancedCoverage
        ? reconstructedCoverage
        : (presentationCoverage && !precomposeBackdrop
            ? FetchLayerBilinearCoverage(source, bgpos, texSize, clampLayer)
            : nearestColor.a);
    float domainCoverage = precomposeBackdrop
        ? FetchLayerBilinearDomainCoverage(bgpos, texSize, clampLayer)
        : artCoverage;
    if (domainCoverage <= 0.0)
        return vec4(0.0);

    return precomposeBackdrop
        ? vec4(enhancedColor.rgb, domainCoverage)
        : vec4(enhancedColor.rgb, artCoverage);
}

vec4 BG0FetchFiltered(vec2 bgpos)
{
    if (ShouldUseEnhancedBGLayer(0) && !gEnable3D)
        return FetchLayerEnhanced(BGLayerTex[0], EnhancedBGLayerTex[0],
                                  bgpos, uBGConfig[0].Size,
                                  uBGConfig[0].Clamp, false,
                                  UseAnyEnhancedTextBGPresentation(0),
                                  UseReconstructedBGCandidate(0),
                                  UseOpaqueTextUnderlay(0), vec3(0.0));
    if (ShouldFilterBGLayer(0) && !gEnable3D)
        return FetchLayerSpline36(BGLayerTex[0], bgpos, uBGConfig[0].Size,
                                  uBGConfig[0].Clamp,
                                  UseEnhancedTextBGPresentation(0),
                                  false, vec3(0.0));

    return BG0Fetch(bgpos / vec2(uBGConfig[0].Size));
}

vec4 BG1FetchFiltered(vec2 bgpos)
{
    if (ShouldUseEnhancedBGLayer(1))
        return FetchLayerEnhanced(BGLayerTex[1], EnhancedBGLayerTex[1],
                                  bgpos, uBGConfig[1].Size,
                                  uBGConfig[1].Clamp, false,
                                  UseAnyEnhancedTextBGPresentation(1),
                                  UseReconstructedBGCandidate(1),
                                  UseOpaqueTextUnderlay(1), vec3(0.0));
    if (ShouldFilterBGLayer(1))
        return FetchLayerSpline36(BGLayerTex[1], bgpos, uBGConfig[1].Size,
                                  uBGConfig[1].Clamp,
                                  UseEnhancedTextBGPresentation(1),
                                  false, vec3(0.0));

    return BG1Fetch(bgpos / vec2(uBGConfig[1].Size));
}

vec4 BG2FetchFiltered(vec2 bgpos, int line)
{
    bool reconstructedCoverage = UseReconstructedBGCandidate(2);
    bool presentationCoverage = UseBilinearAffineBGPresentation(2) ||
                                UseEnhancedTextBGPresentation(2) ||
                                reconstructedCoverage;
    bool precomposeBackdrop = UseAffineConstantBackdropUnderlay(2);
    vec3 backdropColor = vec3(ConvertColor(uScanline[line].BackColor)) / 63.0;
    if (ShouldUseEnhancedBGLayer(2))
        return FetchLayerEnhanced(BGLayerTex[2], EnhancedBGLayerTex[2],
                                  bgpos, uBGConfig[2].Size,
                                  uBGConfig[2].Clamp,
                                  presentationCoverage,
                                  reconstructedCoverage,
                                  reconstructedCoverage,
                                  precomposeBackdrop || UseOpaqueTextUnderlay(2), backdropColor);
    if (ShouldFilterBGLayer(2))
        return FetchLayerSpline36(BGLayerTex[2], bgpos, uBGConfig[2].Size,
                                  uBGConfig[2].Clamp,
                                  presentationCoverage,
                                  precomposeBackdrop, backdropColor);

    return BG2Fetch(bgpos / vec2(uBGConfig[2].Size));
}

vec4 BG3FetchFiltered(vec2 bgpos, int line)
{
    bool reconstructedCoverage = UseReconstructedBGCandidate(3);
    bool presentationCoverage = UseBilinearAffineBGPresentation(3) ||
                                UseEnhancedTextBGPresentation(3) ||
                                reconstructedCoverage;
    bool precomposeBackdrop = UseAffineConstantBackdropUnderlay(3);
    vec3 backdropColor = vec3(ConvertColor(uScanline[line].BackColor)) / 63.0;
    if (ShouldUseEnhancedBGLayer(3))
        return FetchLayerEnhanced(BGLayerTex[3], EnhancedBGLayerTex[3],
                                  bgpos, uBGConfig[3].Size,
                                  uBGConfig[3].Clamp,
                                  presentationCoverage,
                                  reconstructedCoverage,
                                  reconstructedCoverage,
                                  precomposeBackdrop || UseOpaqueTextUnderlay(3), backdropColor);
    if (ShouldFilterBGLayer(3))
        return FetchLayerSpline36(BGLayerTex[3], bgpos, uBGConfig[3].Size,
                                  uBGConfig[3].Clamp,
                                  presentationCoverage,
                                  precomposeBackdrop, backdropColor);

    return BG3Fetch(bgpos / vec2(uBGConfig[3].Size));
}

vec2 BG0CalcPos(vec2 coord, int line)
{
    ivec2 bgoffset = uScanline[line].BGOffset[0].xy;
    vec2 bgpos = vec2(bgoffset.xy) + coord;

    if (uScanline[line].BGMosaicEnable[0])
    {
        bgpos = floor(bgpos) - vec2(MosaicX, 0);
    }

    return bgpos;
}

float BG0CoverageFetchFiltered(vec2 bgpos)
{
    if (gEnable3D)
    {
        if (uDirect3DEndpointMode == 1)
            return 0.0;
        if (uDirect3DEndpointMode == 2 || uDirect3DEndpointMode == 3)
            return 1.0;
    }
    if (!uSplit3DSemantics || !gEnable3D)
        return clamp(BG0FetchFiltered(bgpos).a, 0.0, 1.0);

    return clamp(texture(Direct3DCoverageTex, bgpos / vec2(uBGConfig[0].Size)).a, 0.0, 1.0);
}

float Split3DCoverageWeight(float coverage)
{
    coverage = clamp(coverage, 0.0, 1.0);
    if (!uSharpenSplit3DCoverage)
        return coverage;

    return smoothstep(0.20, 0.50, coverage);
}

vec4 BG0CalcAndFetch(vec2 coord, int line)
{
    vec2 bgpos = BG0CalcPos(coord, line);
    return BG0FetchFiltered(bgpos);
}

float BG0CalcAndFetchCoverage(vec2 coord, int line)
{
    vec2 bgpos = BG0CalcPos(coord, line);
    return BG0CoverageFetchFiltered(bgpos);
}

vec4 BG1CalcAndFetch(vec2 coord, int line)
{
    ivec2 bgoffset = uScanline[line].BGOffset[1].xy;
    vec2 bgpos = vec2(bgoffset.xy) + coord;

    if (uScanline[line].BGMosaicEnable[1])
    {
        bgpos = floor(bgpos) - vec2(MosaicX, 0);
    }

    return BG1FetchFiltered(bgpos);
}

vec2 AffineBGPosition(vec2 coord, int line, int layer)
{
    ivec4 offset = uScanline[line].BGOffset[layer];
    ivec4 matrix = uScanline[line].BGRotscale[layer - 2];
    // The CPU stores a compatible pair in the std140 padding of BGOffset.
    // The continuity check covers the guest LCD's horizontal extent.
    if (uBilinearAffineBGPresentation && uScaleFactor > 1 && (uint(offset.z) & 0x40000000u) != 0u &&
        (uBGConfig[layer].Type >= 2 && uBGConfig[layer].Type <= 5) &&
        coord.x >= 0.0 && coord.x < 256.0)
    {
        ivec2 originDelta = (offset.zw << 16) >> 16;
        ivec2 slopeDelta = (offset.zw << 11) >> 27;
        vec2 from = vec2(offset.xy) + coord.x * vec2(matrix.xz);
        return (from + coord.y * (vec2(originDelta) + coord.x * vec2(slopeDelta))) / 256.0;
    }
    vec4 rotscale = vec4(matrix) / 256.0;
    return vec2(offset.xy) / 256.0 + coord * mat2(rotscale.xy, rotscale.zw);
}

ivec3 WindowedAffineFilterInput(sampler2D source, ivec3 original, int line, int layer, int x)
{
    ivec4 offset = uScanline[line].BGOffset[layer];
    if ((uint(offset.z) >> 30u) != 3u) return original;

    ivec2 slope = uScanline[line].BGRotscale[layer - 2].xz;
    ivec2 origin = offset.xy + x * slope;
    ivec2 delta = (offset.zw << 16) >> 16;
    ivec2 deltaSlope = (offset.zw << 11) >> 27;
    ivec2 vertical = delta + x * deltaSlope;
    ivec2 size = uBGConfig[layer].Size;
    bool clampLayer = uBGConfig[layer].Clamp;
    ivec3 sum = ivec3(0);
    int count = 0;
    for (int i = 1; i <= 3; i += 2) for (int j = 1; j <= 3; j += 2)
    {
        // Keep the native cell's window and layer decision. These are
        // source texels of that layer inside the cell, as on Vulkan.
        ivec2 point = (origin + ((4*i*slope + 4*j*vertical + i*j*deltaSlope) >> 4)) >> 8;
        if (clampLayer && (any(lessThan(point, ivec2(0))) || any(greaterThanEqual(point, size)))) return original;
        vec4 color = texelFetch(source, point & (size - 1), 0);
        if (color.a == 0.0) continue;
        ++count;
        sum += ivec3(color.rgb * 255.0) >> 2;
    }
    // Native coverage already chose this layer. Average only visible samples.
    // Keep the native colour if fewer than two taps support a replacement.
    if (count < 2) return original;
    return (sum + count / 2) / count;
}

vec4 BG2CalcAndFetch(vec2 coord, int line)
{
    // Mosaic repeats the first screen sample of each block. The line
    // origin already accounts for vertical mosaic.
    if (uScanline[line].BGMosaicEnable[2])
        coord = vec2(floor(coord.x) - float(MosaicX), 0.0);

    vec2 bgpos;
    if (uBGConfig[2].Type >= 2)
    {
        // rotscale BG
        bgpos = AffineBGPosition(coord, line, 2);
    }
    else
    {
        // text-mode BG
        bgpos = vec2(uScanline[line].BGOffset[2].xy) + coord;
    }

    if (uBGConfig[2].Type >= 7)
    {
        // hi-res capture
        bgpos.y += uBGConfig[2].MapOffset;
        vec3 capcoord = vec3(bgpos / vec2(uBGConfig[2].Size), uBGConfig[2].TileOffset);

        // due to the possible weirdness of display capture buffers,
        // we need to do custom wraparound handling
        if (uBGConfig[2].Clamp)
        {
            if (any(lessThan(capcoord.xy, vec2(0))) || any(greaterThanEqual(capcoord.xy, vec2(1))))
                return vec4(0);
        }

        if (uBGConfig[2].Type == 7)
            return texture(Capture128Tex, capcoord);
        else
            return texture(Capture256Tex, capcoord);
    }

    return BG2FetchFiltered(bgpos, line);
}

vec4 BG3CalcAndFetch(vec2 coord, int line)
{
    // Mosaic repeats the first screen sample of each block. The line
    // origin already accounts for vertical mosaic.
    if (uScanline[line].BGMosaicEnable[3])
        coord = vec2(floor(coord.x) - float(MosaicX), 0.0);

    vec2 bgpos;
    if (uBGConfig[3].Type >= 2)
    {
        // rotscale BG
        bgpos = AffineBGPosition(coord, line, 3);
    }
    else
    {
        // text-mode BG
        bgpos = vec2(uScanline[line].BGOffset[3].xy) + coord;
    }

    if (uBGConfig[3].Type >= 7)
    {
        // hi-res capture
        bgpos.y += uBGConfig[3].MapOffset;
        vec3 capcoord = vec3(bgpos / vec2(uBGConfig[3].Size), uBGConfig[3].TileOffset);

        // due to the possible weirdness of display capture buffers,
        // we need to do custom wraparound handling
        if (uBGConfig[3].Clamp)
        {
            if (any(lessThan(capcoord.xy, vec2(0))) || any(greaterThanEqual(capcoord.xy, vec2(1))))
                return vec4(0);
        }

        if (uBGConfig[3].Type == 7)
            return texture(Capture128Tex, capcoord);
        else
            return texture(Capture256Tex, capcoord);
    }

    return BG3FetchFiltered(bgpos, line);
}

void CalcSpriteMosaic(in ivec2 coord, out ivec4 objflags, out vec4 objcolor)
{
    objflags = ivec4(0);
    objcolor = vec4(0);

    for (int i = 0; i < 16; i++)
    {
        ivec2 curpos = ivec2(coord.x - 15 + i, coord.y);

        if (curpos.x < 0)
        {
            objflags = ivec4(0);
            objcolor = vec4(0);
        }
        else
        {
            int mosx = HorizontalMosaicPhase(curpos.x, uScanline[curpos.y].MosaicSize.z);
            ivec2 objcoord = OBJTexCoordFromNative(curpos);
            vec4 color = texelFetch(OBJLayerTex, ivec3(objcoord, 0), 0);
            ivec4 flags = ivec4(texelFetch(OBJLayerTex, ivec3(objcoord, 1), 0) * 255.0);

            bool latch = ShouldLatchOBJMosaic(uint(mosx),flags.g!=0,objflags.g!=0,
                uint(flags.a),uint(objflags.a));

            if (latch)
            {
                objflags = flags;
                objcolor = color;
            }
        }
    }
}

vec4 CompositeLayers()
{
    oPresentation = vec4(0.0);
    oPresentationUnderlay = vec4(0.0);
    oOverlapSemantic = vec4(0.0);
    oOverlapUnderlay = vec4(0.0);
    oOverlapDecisions = vec4(0.0);

    ivec2 coord = ivec2(fTexcoord.zw);
    vec2 bgcoord = vec2(fTexcoord.x, fract(fTexcoord.y));
    int xpos = int(fTexcoord.x);
    int line = int(fTexcoord.y);

    if (uUseScanlineCompositorState)
    {
        gBGPrio = uScanline[line].BGPrio;
        gEnableOBJ = uScanline[line].EnableOBJ && !uForceOBJDisabled;
        gEnable3D = uScanline[line].Enable3D;
    }
    else
    {
        gBGPrio = uBGPrio;
        gEnableOBJ = uEnableOBJ && !uForceOBJDisabled;
        gEnable3D = uEnable3D;
    }

    bool scanlineBlend = uUseScanlineCompositorState || uUseScanlineBlendState;
    gBlendCnt = scanlineBlend ? uScanline[line].BlendCnt : uBlendCnt;
    gBlendEffect = scanlineBlend ? uScanline[line].BlendEffect : uBlendEffect;
    gBlendCoef = scanlineBlend ? uScanline[line].BlendCoef : uBlendCoef;

    if (uScanline[line].MosaicSize.x > 0)
        MosaicX = HorizontalMosaicPhase(int(bgcoord.x), uScanline[line].MosaicSize.x);

    ivec4 col1 = ivec4(ConvertColor(uScanline[line].BackColor), 0x20);
    int mask1 = 0x20;
    int debugPath1 = DebugPath_Backdrop;
    ivec4 col2 = ivec4(0);
    int mask2 = 0;
    ivec4 col3 = ivec4(0);
    int mask3 = 0;
    float visualCoverage1 = 1.0;
    float visualCoverage2 = 0.0;
    bool specialcase = false;
    int specialType = 0;
    int specialType2 = 0;

    vec4 layercol[6];
    layercol[0] = BG0CalcAndFetch(bgcoord, line);
    layercol[1] = BG1CalcAndFetch(bgcoord, line);
    if (uDirect3DEndpointMode == 4 || uDirect3DEndpointMode == 5)
    {
        // Exactly one of BG2/BG3 is enabled. Keep its priority and mask.
        layercol[2] = layercol[3] = vec4(vec3(float(uDirect3DEndpointMode - 4)), 1.0);
    }
    else
    {
        layercol[2] = BG2CalcAndFetch(bgcoord, line);
        layercol[3] = BG3CalcAndFetch(bgcoord, line);
    }

    float direct3DVisualCoverage = BG0CalcAndFetchCoverage(bgcoord, line);

    ivec4 objflags;
    vec4 objcoverage = vec4(0.0);
    vec4 xbrzPresentationColor = vec4(0.0);
    vec4 xbrzPresentationFlags = vec4(0.0);
    vec4 xbrzPresentationCoverage = vec4(0.0);
    bool presentationContour2x = false;
    if (uScanline[line].MosaicSize.z > 0)
    {
        CalcSpriteMosaic(ivec2(fTexcoord.xy), objflags, layercol[4]);
    }
    else
    {
        ivec2 objcoord = OBJTexCoordFromOutput(coord);
        layercol[4] = texelFetch(OBJLayerTex, ivec3(objcoord, 0), 0);
        layercol[5] = texelFetch(OBJLayerTex, ivec3(objcoord, 1), 0);
        objcoverage = texelFetch(OBJLayerTex, ivec3(objcoord, 2), 0);
        objflags = ivec4(layercol[5] * 255.0);
        if (uUseXBRZPresentationContour)
        {
            presentationContour2x = all(equal(
                textureSize(XBRZPresentationOBJLayerTex, 0).xy,
                textureSize(OBJLayerTex, 0).xy * 2));
            if (!presentationContour2x)
            {
                xbrzPresentationColor = texelFetch(
                    XBRZPresentationOBJLayerTex, ivec3(objcoord, 0), 0);
                xbrzPresentationFlags = texelFetch(
                    XBRZPresentationOBJLayerTex, ivec3(objcoord, 1), 0);
                xbrzPresentationCoverage = texelFetch(
                    XBRZPresentationOBJLayerTex, ivec3(objcoord, 2), 0);
            }
        }
    }

    int winmask = uScanline[line].WinMask;
    // WINOUT still applies on lines outside the vertical window.
    gWindowedSpriteBlend = uScanline[line].WinRegs != 0xffffffffu && gBlendEffect == 1;
    bool inside_win0 = InsideWindowRegion(uint(xpos), uint(uScanline[line].WinPos[0]),
        uint(uScanline[line].WinPos[1]), uint(winmask));
    bool inside_win1 = InsideWindowRegion(uint(xpos), uint(uScanline[line].WinPos[2]),
        uint(uScanline[line].WinPos[3]), uint(winmask) >> 3u);

    uint winregs = uScanline[line].WinRegs;
    uint winsel = SelectWindowPermissions(winregs, inside_win0, inside_win1, objflags.b > 0);
#ifndef STANDARD_COMPOSITOR
    float windowWeight = 1.0;
    if (uWindowBackground != 0 && layercol[4].a == 0.0 && !inside_win0 && !inside_win1 &&
        objcoverage.r > 0.0 && objcoverage.r < 1.0)
    {
        // At the fringe always evaluate the visible side of the window.
        windowWeight = (winregs & uint(uWindowBackground)) != 0u ? 1.0 - objcoverage.r : objcoverage.r;
        winsel |= uint(uWindowBackground);
    }
#endif

    for (int prio = 3; prio >= 0; prio--)
    {
        for (int bg = 3; bg >= 0; bg--)
        {
            if ((gBGPrio[bg] == prio) && (layercol[bg].a > 0) && ((winsel & (1u << bg)) != 0u))
            {
                col3 = col2;
                mask3 = mask2 >> 8;
                col2 = col1;
                mask2 = mask1 << 8;
                visualCoverage2 = visualCoverage1;
                specialType2 = specialType;
                col1 = ivec4(layercol[bg] * 255.0) >> ivec4(2,2,2,3);
                mask1 = (1 << bg);
                visualCoverage1 = ((bg == 0) && gEnable3D)
                    ? direct3DVisualCoverage
                    : (UseBilinearAffineBGPresentation(bg) ||
                       UseAnyEnhancedTextBGPresentation(bg)
                        ? clamp(layercol[bg].a, 0.0, 1.0) : 1.0);
                debugPath1 = LayerDebugPath(bg);
                specialcase = (bg == 0) && gEnable3D;
                specialType = specialcase ? 1 : 0;
            }
        }

        if (gEnableOBJ && (objflags.a == prio) && (layercol[4].a > 0) && ((winsel & (1u << 4)) != 0u))
        {
            col3 = col2;
            mask3 = mask2 >> 8;
            col2 = col1;
            mask2 = mask1 << 8;
            visualCoverage2 = visualCoverage1;
            specialType2 = specialType;
            col1 = ivec4(layercol[4] * 255.0) >> ivec4(2,2,2,3);
            mask1 = (1 << 4);
            visualCoverage1 =
                uUseEnhancedOBJPresentationCoverage &&
                    (objcoverage.g > 0.5 || objcoverage.a > 0.5)
                    ? clamp(objcoverage.r, 0.0, 1.0)
                    : 1.0;
            debugPath1 = uLayerFilterMode == LayerFilter_Spline36 &&
                         !uAffineSourceEnhancementOnly
                ? DebugPath_FilteredOBJ
                : DebugPath_OBJ;
            specialcase = (objflags.r != 0);
            specialType = objflags.r == 0 ? 0 : (objflags.r == 1 ? 2 : 3);
        }
    }

    int effect = 0;
    int eva, evb, evy = gBlendCoef[2];
    ivec4 preEffectCol1 = col1;
    ivec4 preEffectCol2 = col2;
    ivec4 preEffectCol3 = col3;

    uint selectedEffect = LayerColorEffect(uint(mask1), uint(mask2 >> 8),
        uint(specialType), uint(col1.a), uint(gBlendCnt), uint(gBlendEffect),
        uint(gBlendCoef[0]), uint(gBlendCoef[1]), uint(gBlendCoef[2]), (winsel & 32u) != 0u);
    effect = int(selectedEffect & 7u);
    eva = effect == 4 ? (col1.a & 31) + 1 : int((selectedEffect >> 8u) & 31u);
    evb = effect == 4 ? 32 - eva : int((selectedEffect >> 16u) & 31u);

    // The native pixel supplies coverage, the window mask and blend operands.
    if (uWindowedAffineFilterInput)
    {
        if (mask1 == (1 << 2)) col1.rgb = WindowedAffineFilterInput(BGLayerTex[2], col1.rgb, line, 2, xpos);
        if (mask1 == (1 << 3)) col1.rgb = WindowedAffineFilterInput(BGLayerTex[3], col1.rgb, line, 3, xpos);
    }

    if (effect == 1)
    {
        // blending
        col1 = ((col1 * eva) + (col2 * evb) + 0x8) >> 4;
        col1 = min(col1, 0x3F);
    }
    else if (effect == 2)
    {
        // brightness up
        col1 = ApplyBrightnessEffect(col1, effect, evy);
    }
    else if (effect == 3)
    {
        // brightness down
        col1 = ApplyBrightnessEffect(col1, effect, evy);
    }
    else if (effect == 4)
    {
        // 3D layer blending
        col1 = ((col1 * eva) + (col2 * evb) + 0x10) >> 5;
    }

    // When a translucent polygon covers an affine BG, its second
    // operand changes to the backdrop outside the BG silhouette.
    if (gEnable3D && mask1 == 1 && (mask2 & 0xC00) != 0 &&
        visualCoverage2 < 1.0 && uBilinearAffineBGPresentation && !uSplit3DSemantics)
    {
        ivec4 exposed = ResolveExposedWinner(preEffectCol1, 1, 1, preEffectCol3, mask3,
            (winsel & 32u) != 0u);
        col1 = ResolvePresentationCoverage(exposed, col1, visualCoverage2);
    }

    if (uSplit3DSemantics)
    {
        col1 = ResolveSplit3DCoverage(preEffectCol1, preEffectCol2, col1,
            uint(mask1), uint(mask2 >> 8), uint(effect), visualCoverage1,
            visualCoverage2, uSharpenSplit3DCoverage);
    }

    if (uDirect3DEndpointMode == 6 || uDirect3DEndpointMode == 7)
    {
        // The white sample would clip in additive blends. Emit the weight
        // of the selected captured operand directly, before saturation.
        int layer = 1 << (uDirect3DEndpointMode - 4);
        int weight = mask1 == layer ? 16 : 0;
        if (effect == 1)
            weight = mask1 == layer ? eva : (mask2 >> 8) == layer ? evb : 0;
        else if (mask1 == layer && (effect == 2 || effect == 3))
            weight = 16 - evy;
        oPresentation = vec4(float(winsel & 63u) / 255.0);
        oPresentationUnderlay = vec4(vec3(float(min(weight * 16, 252)) / 255.0), 1.0);
        // The synthetic black bitmap contributes zero. Keep the other
        // operand's fractional bits until the actual background is known.
        if (effect == 1 && (mask1 == layer || (mask2 >> 8) == layer))
            return vec4(vec3(preEffectCol1.rgb * eva + preEffectCol2.rgb * evb) / (4.0 * 255.0), 1.0);
        return vec4(vec3(col1.rgb << 2) / 255.0, 1.0);
    }

    oOverlapSemantic = vec4(vec3(col1.rgb << 2) / 255.0, 1.0);
    // The semantic winner still carries straight RGB here. Complete an
    // ordinary OBJ's reconstructed coverage before an affine candidate uses
    // it as a visual base. Otherwise even a nearly transparent affine tap
    // can suppress the ordinary coverage below and expose opaque fringe RGB.
    // Keep preEffectCol1/2 and identity unchanged for DS material equations.
    bool ordinaryOBJCoverageCompleted =
        uUseEnhancedOBJPresentationCoverage && mask1 == (1 << 4) &&
        objcoverage.g <= 0.5 && objcoverage.a > 0.5;
    ivec4 ordinaryForeground = col1;
    int exposedBGPriority = -1;
    if (ordinaryOBJCoverageCompleted)
    {
        ivec4 presentationUnderlay = ResolveExposedWinner(
            preEffectCol2, mask2 >> 8, specialType2,
            preEffectCol3, mask3, (winsel & (1u << 5)) != 0u);
        // At a partially covered ordinary sprite, a lower affine sprite can
        // still be visible in front of the next background.
        if (visualCoverage1 < 1.0 && objflags.r == 0)
            exposedBGPriority = BackgroundPriority(mask2 >> 8);
        oPresentation = vec4(vec3(col1.rgb << 2) / 255.0,
                             clamp(visualCoverage1, 0.0, 1.0));
        oPresentationUnderlay = vec4(
            vec3(presentationUnderlay.rgb << 2) / 255.0, 1.0);
        col1 = ResolvePresentationCoverage(presentationUnderlay, col1, visualCoverage1);
    }

    // Fractional affine coverage can expose an ordinary sprite. Keep that
    // visual operand separate from the native BG used for DS material effects.
    bool contourMayExposeUnderlay = uUseXBRZPresentationContour &&
        (presentationContour2x || xbrzPresentationColor.a <= 0.0 ||
         (uPresentationContourPremultiplied ? xbrzPresentationColor.a : xbrzPresentationCoverage.r) < 1.0);
    bool affineOverOrdinary = uOrdinaryUnderlay.x != 0 && mask1 == (1 << 4) &&
        objcoverage.g > 0.5 && (contourMayExposeUnderlay || visualCoverage1 < 1.0);
    ivec4 lowerOBJColor = ivec4(0);
    if (affineOverOrdinary)
    {
        bool fx = (winsel & (1u << 5)) != 0u;
        ivec4 bg = ResolveExposedWinner(preEffectCol2, mask2 >> 8, specialType2,
                                        preEffectCol3, mask3, fx);
        int frontKey = objflags.a * 128 + int(objcoverage.b * 255.0 + 0.5);
        lowerOBJColor = ResolveOrdinaryUnderAffine(coord, frontKey, bg, preEffectCol2, mask2 >> 8, fx);
    }

    bool usedXBRZPresentationContour = false;
    if (uUseXBRZPresentationContour && presentationContour2x &&
        (winsel & (1u << 4)) != 0u)
    {
        ivec2 baseSubpixel = coord * 2;
        ivec2 offsets[4] = ivec2[4](
            ivec2(0, 0), ivec2(1, 0),
            ivec2(0, 1), ivec2(1, 1));
        // Missing coverage can remove a semantic winner only when this
        // presentation represents its material. Normal-only premultiplied
        // bands omit special OBJ, so an absent candidate must preserve their
        // completed DS result rather than expose the background below them.
        bool replaceableSemanticAffineTop =
            mask1 == (1 << 4) && objcoverage.g > 0.5 &&
            SupportsPresentationOBJMaterial(objflags.r) &&
            (!uPresentationContourPremultiplied || objflags.r == 0);
        bool presentationEffectsEnabled =
            (winsel & (1u << 5)) != 0u;
        ivec4 completedSemanticUnderlay = ResolveExposedWinner(
            preEffectCol2,
            mask2 >> 8,
            specialType2,
            preEffectCol3,
            mask3,
            presentationEffectsEnabled);
        if (affineOverOrdinary) completedSemanticUnderlay = lowerOBJColor;
        oOverlapUnderlay = vec4(vec3(completedSemanticUnderlay.rgb << 2) / 255.0, 1.0);
        vec4 noCandidateColor = replaceableSemanticAffineTop
            ? vec4(completedSemanticUnderlay) : vec4(col1);
        vec4 resolvedSum = vec4(0.0);
        bool anyAdmittedCandidate = false;
        bool unsupportedCandidateMaterial = false;

        for (int tap = 0; tap < 4; tap++)
        {
            ivec2 subpixel = baseSubpixel + offsets[tap];
            vec4 presentationColor = texelFetch(
                XBRZPresentationOBJLayerTex, ivec3(subpixel, 0), 0);
            vec4 presentationFlags = texelFetch(
                XBRZPresentationOBJLayerTex, ivec3(subpixel, 1), 0);
            vec4 presentationCoverage = texelFetch(
                XBRZPresentationOBJLayerTex, ivec3(subpixel, 2), 0);
            int presentationSpecialType =
                int(presentationFlags.r * 255.0 + 0.5);
            bool supportedMaterial =
                SupportsPresentationOBJMaterial(presentationSpecialType) &&
                (!uPresentationContourPremultiplied ||
                 presentationSpecialType == 0);
            if (presentationCoverage.g <= 0.5)
            {
                oOverlapDecisions[tap] = (replaceableSemanticAffineTop ? 1.0 : 2.0) / 255.0;
                resolvedSum += noCandidateColor;
                continue;
            }
            if (!supportedMaterial)
            {
                // This is not a geometric hole in the reconstructed
                // contour. The candidate exists, but this path cannot yet
                // reproduce its material/effect equation. Abort the whole
                // presentation replacement and retain the already-resolved
                // semantic winner instead of mistaking rejection for
                // transparency into the underlay.
                oOverlapDecisions[tap] = 3.0 / 255.0;
                unsupportedCandidateMaterial = true;
                break;
            }
            if (presentationColor.a <= 0.0)
            {
                oOverlapDecisions[tap] = 4.0 / 255.0;
                resolvedSum += noCandidateColor;
                continue;
            }

            int candidatePriority =
                int(presentationFlags.a * 255.0 + 0.5);
            int candidateIndex =
                int(presentationCoverage.b * 255.0 + 0.5);
            int candidateTotalPriority =
                candidatePriority * 128 + candidateIndex;

            bool blockedBySemanticOBJ = false;
            bool sameSemanticAffineOBJ = false;
            if (layercol[4].a > 0.0)
            {
                int semanticPriority = objflags.a;
                int semanticIndex =
                    int(objcoverage.b * 255.0 + 0.5);
                int semanticTotalPriority =
                    semanticPriority * 128 + semanticIndex;
                blockedBySemanticOBJ =
                    candidateTotalPriority > semanticTotalPriority;
                sameSemanticAffineOBJ = objcoverage.g > 0.5 &&
                    candidateTotalPriority == semanticTotalPriority;
            }

            bool candidateWins = !blockedBySemanticOBJ;
            if (candidateWins && mask1 == (1 << 4))
            {
                candidateWins = sameSemanticAffineOBJ ||
                    layercol[4].a <= 0.0 ||
                    candidateTotalPriority <= objflags.a * 128 +
                        int(objcoverage.b * 255.0 + 0.5);
            }
            else if (candidateWins && (mask1 & 0xF) != 0)
            {
                candidateWins = candidatePriority <= BackgroundPriority(mask1);
            }

            bool behindOrdinary = blockedBySemanticOBJ && candidatePriority <= exposedBGPriority;
            if (!candidateWins && !behindOrdinary)
            {
                oOverlapDecisions[tap] = (blockedBySemanticOBJ ? 5.0 : 6.0) / 255.0;
                resolvedSum += vec4(col1);
                continue;
            }

            oOverlapDecisions[tap] =
                (sameSemanticAffineOBJ && mask1 == (1 << 4) ? 7.0 : 8.0) / 255.0;
            float presentationWeight = clamp(
                uPresentationContourPremultiplied
                    ? presentationColor.a
                    : presentationCoverage.r,
                0.0, 1.0);
            vec3 presentationRGB = presentationColor.rgb;
            if (uPresentationContourPremultiplied)
            {
                presentationRGB /= max(presentationWeight, 0.00001);
            }
            ivec4 presentationForeground = ivec4(
                vec4(clamp(presentationRGB, 0.0, 1.0), presentationColor.a) * 255.0) >>
                ivec4(2, 2, 2, 3);
            bool overExposedBG = behindOrdinary || (sameSemanticAffineOBJ && mask1 == (1 << 4));
            ivec4 presentationMaterialUnderlay =
                overExposedBG
                    ? preEffectCol2 : preEffectCol1;
            ivec4 presentationUnderlay =
                overExposedBG
                    ? completedSemanticUnderlay : col1;
            int presentationUnderlayMask =
                overExposedBG
                    ? (mask2 >> 8) : mask1;
            presentationForeground = CompletePresentationOBJForeground(
                presentationForeground,
                presentationSpecialType,
                presentationMaterialUnderlay,
                presentationUnderlayMask,
                presentationEffectsEnabled);
            ivec4 sampleColor = ResolvePresentationCoverage(presentationUnderlay, presentationForeground, presentationWeight);
            if (behindOrdinary)
                sampleColor = ResolvePresentationCoverage(sampleColor, ordinaryForeground, visualCoverage1);
            resolvedSum += vec4(sampleColor);
            anyAdmittedCandidate = true;
        }

        if (!unsupportedCandidateMaterial &&
            (anyAdmittedCandidate || replaceableSemanticAffineTop))
        {
            col1 = ivec4(clamp(resolvedSum * 0.25 + vec4(0.5),
                               vec4(0.0), vec4(63.0)));
            usedXBRZPresentationContour = true;
        }
    }
    else if (uUseXBRZPresentationContour &&
        xbrzPresentationColor.a > 0.0 &&
        xbrzPresentationCoverage.g > 0.5 &&
        (winsel & (1u << 4)) != 0u)
    {
        int presentationSpecialType =
            int(xbrzPresentationFlags.r * 255.0 + 0.5);
        bool supportedMaterial =
            SupportsPresentationOBJMaterial(presentationSpecialType) &&
            (!uPresentationContourPremultiplied ||
             presentationSpecialType == 0);
        int candidatePriority = int(xbrzPresentationFlags.a * 255.0 + 0.5);
        int candidateIndex = int(xbrzPresentationCoverage.b * 255.0 + 0.5);
        int candidateTotalPriority = candidatePriority * 128 + candidateIndex;

        bool blockedBySemanticOBJ = false;
        bool sameSemanticAffineOBJ = false;
        if (layercol[4].a > 0.0)
        {
            int semanticPriority = objflags.a;
            int semanticIndex = int(objcoverage.b * 255.0 + 0.5);
            int semanticTotalPriority = semanticPriority * 128 + semanticIndex;
            blockedBySemanticOBJ = candidateTotalPriority > semanticTotalPriority;
            sameSemanticAffineOBJ = objcoverage.g > 0.5 &&
                candidateTotalPriority == semanticTotalPriority;
        }

        bool candidateWins = supportedMaterial && !blockedBySemanticOBJ;
        if (candidateWins && mask1 == (1 << 4))
        {
            candidateWins = sameSemanticAffineOBJ ||
                layercol[4].a <= 0.0 ||
                candidateTotalPriority <= objflags.a * 128 +
                    int(objcoverage.b * 255.0 + 0.5);
        }
        else if (candidateWins && (mask1 & 0xF) != 0)
        {
            candidateWins = candidatePriority <= BackgroundPriority(mask1);
        }

        bool behindOrdinary = supportedMaterial && blockedBySemanticOBJ && candidatePriority <= exposedBGPriority;
        if (candidateWins || behindOrdinary)
        {
            bool presentationEffectsEnabled =
                (winsel & (1u << 5)) != 0u;
            ivec4 completedSemanticUnderlay = ResolveExposedWinner(
                preEffectCol2,
                mask2 >> 8,
                specialType2,
                preEffectCol3,
                mask3,
                presentationEffectsEnabled);
            if (affineOverOrdinary) completedSemanticUnderlay = lowerOBJColor;
            vec3 presentationRGB = xbrzPresentationColor.rgb;
            if (uPresentationContourPremultiplied)
            {
                presentationRGB /= max(xbrzPresentationColor.a, 0.00001);
            }
            ivec4 presentationForeground = ivec4(
                vec4(clamp(presentationRGB, 0.0, 1.0), xbrzPresentationColor.a) * 255.0) >>
                ivec4(2, 2, 2, 3);
            bool overExposedBG = behindOrdinary || (sameSemanticAffineOBJ && mask1 == (1 << 4));
            ivec4 presentationMaterialUnderlay =
                overExposedBG
                    ? preEffectCol2 : preEffectCol1;
            ivec4 presentationUnderlay =
                overExposedBG
                    ? completedSemanticUnderlay : col1;
            int presentationUnderlayMask =
                overExposedBG
                    ? (mask2 >> 8) : mask1;
            presentationForeground = CompletePresentationOBJForeground(
                presentationForeground,
                presentationSpecialType,
                presentationMaterialUnderlay,
                presentationUnderlayMask,
                presentationEffectsEnabled);
            float presentationWeight = clamp(
                uPresentationContourPremultiplied
                    ? xbrzPresentationColor.a
                    : xbrzPresentationCoverage.r,
                0.0, 1.0);
            col1 = ResolvePresentationCoverage(presentationUnderlay, presentationForeground, presentationWeight);
            if (behindOrdinary)
            {
                // Keep the ordinary sprite as the foreground in both the
                // displayed color and the exported coverage/underlay pair.
                oPresentationUnderlay = vec4(vec3(col1.rgb << 2) / 255.0, 1.0);
                col1 = ResolvePresentationCoverage(col1, ordinaryForeground, visualCoverage1);
            }
            else
            {
                oPresentation = vec4(vec3(presentationForeground.rgb << 2) / 255.0, presentationWeight);
                oPresentationUnderlay = vec4(vec3(presentationUnderlay.rgb << 2) / 255.0, 1.0);
            }
            usedXBRZPresentationContour = true;
        }
    }

    // An empty output-grid contour is a valid presentation result, just as
    // an empty tap is in the 2x path. Remove only a semantic winner whose
    // material this presentation represents. Normal-only unions must retain
    // special OBJ operations (including shadows) that they do not contain.
    else if (uUseXBRZPresentationContour && !presentationContour2x &&
        xbrzPresentationColor.a <= 0.0 &&
        (winsel & (1u << 4)) != 0u &&
        mask1 == (1 << 4) && objcoverage.g > 0.5 &&
        SupportsPresentationOBJMaterial(objflags.r) &&
        (!uPresentationContourPremultiplied || objflags.r == 0))
    {
        col1 = affineOverOrdinary ? lowerOBJColor : ResolveExposedWinner(
            preEffectCol2, mask2 >> 8, specialType2,
            preEffectCol3, mask3, (winsel & (1u << 5)) != 0u);
        usedXBRZPresentationContour = true;
    }

    // Enhanced affine OBJ keeps native binary presence and priority above,
    // then uses its independently reconstructed alpha only to soften the
    // already-resolved winner over the semantic layer below. Effects remain
    // outside this first bounded capability.
    if (!ordinaryOBJCoverageCompleted && !usedXBRZPresentationContour &&
        uUseEnhancedOBJPresentationCoverage &&
        mask1 == (1 << 4) &&
        (objcoverage.g > 0.5 || objcoverage.a > 0.5))
    {
        // Apply presentation coverage after the exact DS winner/effect has
        // been evaluated. This also serves the unified ordinary-OBJ surface:
        // layer 2.a marks reconstructed presentation coverage without
        // changing semantic presence or the authored mode-1/bitmap alpha.
        ivec4 presentationUnderlay = affineOverOrdinary ? lowerOBJColor : ResolveExposedWinner(
            preEffectCol2,
            mask2 >> 8,
            specialType2,
            preEffectCol3,
            mask3,
            (winsel & (1u << 5)) != 0u);
        oPresentation = vec4(vec3(col1.rgb << 2) / 255.0,
                             clamp(visualCoverage1, 0.0, 1.0));
        oPresentationUnderlay = vec4(
            vec3(presentationUnderlay.rgb << 2) / 255.0, 1.0);
        col1 = ResolvePresentationCoverage(presentationUnderlay, col1, visualCoverage1);
    }

    // Cheap affine-BG presentation experiment. Fractional native-alpha
    // coverage is allowed to extend into the bilinear footprint and is
    // consumed only after priority/window selection and winner-local color
    // effects. This is presentation, not literal DS ownership.
    if ((mask1 == (1 << 0) &&
         (UseAnyEnhancedTextBGPresentation(0) ||
          UseBilinearAffineBGPresentation(0))) ||
        (mask1 == (1 << 1) &&
         (UseAnyEnhancedTextBGPresentation(1) ||
          UseBilinearAffineBGPresentation(1))) ||
        (mask1 == (1 << 2) &&
         (UseAnyEnhancedTextBGPresentation(2) ||
          UseBilinearAffineBGPresentation(2))) ||
        (mask1 == (1 << 3) &&
         (UseAnyEnhancedTextBGPresentation(3) ||
          UseBilinearAffineBGPresentation(3))))
    {
        // Presentation coverage crosses a semantic layer boundary. Resolve
        // the second semantic winner as if this fractional candidate were
        // absent, including that winner's own special/material alpha or DS
        // Target-1 operation against the third ordered operand. Mixing raw
        // preEffectCol2 here leaks moving lower-layer content whenever its
        // completed result differs from the raw sample.
        int underlayTarget1Mask = mask2 >> 8;
        ivec4 presentationUnderlay = ResolveExposedWinner(
            preEffectCol2,
            underlayTarget1Mask,
            specialType2,
            preEffectCol3,
            mask3,
            (winsel & (1u << 5)) != 0u);
        col1 = ResolvePresentationCoverage(presentationUnderlay, col1, visualCoverage1);
    }

#ifndef STANDARD_COMPOSITOR
    if (windowWeight < 1.0)
        col1 = ResolvePresentationCoverage(ivec4(ConvertColor(uScanline[line].BackColor), 0x20),
                                           col1, windowWeight);

    if (uStackSettings.x > 0 && gEnableOBJ && (winsel & 16u) != 0u &&
        uScanline[line].MosaicSize.z == 0 && uDirect3DEndpointMode == 0 &&
        all(greaterThanEqual(ivec2(xpos, line), uStackBounds.xy)) &&
        all(lessThan(ivec2(xpos, line), uStackBounds.zw)))
    {
        vec3 completed;
        if (ResolveAffineStack(coord, presentationContour2x, layercol, winsel, ConvertColor(uScanline[line].BackColor), completed))
        {
            col1.rgb = ivec3(completed);
            oPresentation = vec4(vec3(col1.rgb << 2) / 255.0, 1.0);
            oPresentationUnderlay = vec4(0);
        }
    }
#endif

    if (uDirect3DEndpointMode != 0)
    {
        // Endpoint reconstruction also needs the compositor's semantic
        // decision about Direct3D alpha. A nonzero 3D texel is normally an
        // ordinary selected BG0 sample; its 5-bit alpha becomes a blend
        // coefficient only when the selected layer below is a configured
        // Target 2. Export that decision alongside the opaque-black probe so
        // the high-resolution operator does not mistake internal 3D edge
        // coverage for transparency into a hidden 2D layer.
        bool direct3DUsesMaterialAlpha =
            mask1 == (1 << 0) && effect == 4;
        oPresentation = vec4(direct3DUsesMaterialAlpha ? 1.0 : 0.0,
                             mask1 == (1 << 0) ? 1.0 : 0.0,
                             0.0, 1.0);
        oPresentationUnderlay = vec4(0.0);
    }

    vec3 finalColor = vec3(col1.rgb << 2) / 255.0;
    if (uDebugTintBySource == 2)
    {
        int underlayMask = mask2 >> 8;
        int underlaySpecialType = underlayMask == (1 << 0) && gEnable3D
            ? 1 : 0;
        vec3 selectedTint = DebugTintColor(mask1, specialType);
        vec3 underlayTint = DebugTintColor(underlayMask,
                                           underlaySpecialType);
        finalColor = mix(underlayTint, selectedTint,
                         clamp(visualCoverage1, 0.0, 1.0));
    }
    else if (uDebugTintBySource == 1)
    {
        vec3 tint = DebugPathTint(mask1, specialType, debugPath1);
        finalColor = ApplyDiagnosticTint(finalColor, tint);
    }

    return vec4(finalColor, 1);
}

void main()
{
    oColor = CompositeLayers();
}
