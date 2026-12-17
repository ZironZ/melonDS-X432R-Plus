// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef MELONDS_LAYER_COMPOSITION_RULES
#define MELONDS_LAYER_COMPOSITION_RULES

// Compiled as C++ and GLSL. Lower keys are in front: OBJ wins ties, then
// BG0..BG3. Resource access and color representation belong to the caller.
#ifdef __cplusplus
#include "types.h"
namespace melonDS
{
#define LAYER_UINT u32
#define LAYER_FN static constexpr
#else
#define LAYER_UINT uint
#define LAYER_FN
#endif

// The scanline latch has already resolved vertical activity and horizontal
// wrapping. Native rectangle boundaries stay on integer pixels at every scale.
LAYER_FN bool InsideWindowRegion(LAYER_UINT x,LAYER_UINT left,LAYER_UINT right,LAYER_UINT regions)
{
    LAYER_UINT region=x<left?0u:x<right?1u:2u;
    return (regions&(1u<<region))!=0u;
}

// Hardware precedence: WIN0, WIN1, OBJ window, outside. API mask generation
// and optional widescreen extension policies do not belong in this decision.
LAYER_FN LAYER_UINT SelectWindowPermissions(LAYER_UINT registers,bool win0,bool win1,bool object)
{
    LAYER_UINT shift=win0?24u:win1?16u:object?8u:0u;
    return (registers>>shift)&255u;
}

// Only five layer enables and the effect enable are implemented. Rectangular
// windows take precedence independently; an equal OBJ/outside class cannot
// expose another contributor or change its drawing/effect metadata.
LAYER_FN bool OBJWindowChangesPermissions(LAYER_UINT registers)
{
    return ((registers^(registers>>8u))&63u)!=0u;
}

// OBJ mosaic latches the completed sprite layer, including transparent-pixel
// flags. OAM transparency must not turn this into independent sprite blocks.
LAYER_FN bool ShouldLatchOBJMosaic(LAYER_UINT phase,bool currentMosaic,bool latchedMosaic,
    LAYER_UINT currentPriority,LAYER_UINT latchedPriority)
{
    return phase==0u||!currentMosaic||!latchedMosaic||currentPriority<latchedPriority;
}

// Keep the native hot path unpacked. GPU upload/shader callers can use the
// packed wrapper below without forcing CPU composition through that encoding.
struct LayerColorEffectIntent
{
    LAYER_UINT Mode;
    LAYER_UINT EVA;
    LAYER_UINT EVB;
#ifdef __cplusplus
    constexpr u32 Pack() const { return Mode | (EVA << 8) | (EVB << 16); }
#endif
};
#ifdef __cplusplus
#define LAYER_EFFECT(mode, eva, evb) LayerColorEffectIntent{mode, eva, evb}
#else
#define LAYER_EFFECT(mode, eva, evb) LayerColorEffectIntent(mode, eva, evb)
#endif

// Keep the established capture BG2/BG3 slots first while admitting BG0/BG1.
// Bit zero retains its existing live-3D meaning; reconstructed text BG0 has
// its own intent bit. These mappings contain no backend resource decisions.
LAYER_FN LAYER_UINT BGArtworkSlot(LAYER_UINT layer) { return (layer + 2u) & 3u; }
LAYER_FN LAYER_UINT BGArtworkMask(LAYER_UINT layer) { return layer == 0u ? 64u : 1u << layer; }
// Row intent supplied by the shared bounded blend proof, not a source offset.
LAYER_FN LAYER_UINT BGResolvedBlendMask(LAYER_UINT layer) { return 1u << (8u+layer); }
LAYER_FN LAYER_UINT BGPreparedBackdropMask(LAYER_UINT layer) { return 1u << (12u+layer); }

// Proof of a bounded semantic text-BG-over-affine/backdrop equation. Native
// layer ownership and EVA/EVB stay authoritative; reconstructed coverage is
// consumed only after completing the winner and the exposed underlay.
LAYER_FN bool HasResolvedTextBGAlphaBlend(LAYER_UINT visible, LAYER_UINT text,
    LAYER_UINT affine, LAYER_UINT first, LAYER_UINT second, LAYER_UINT effect,
    bool unsafeOBJ)
{
    LAYER_UINT visibleText=visible&text&15u,visibleAffine=visible&affine&15u;
    LAYER_UINT allowedSecond=visibleAffine|32u;
    return effect==1u && first!=0u && second!=0u &&
        (first&visibleText)!=0u && (first&~visibleText)==0u &&
        (second&allowedSecond)!=0u && (second&~allowedSecond)==0u && !unsafeOBJ;
}

// Shared admission for reconstructed BG support. A completed backdrop proof
// may authorize target-2 alpha; mixed unproven target membership stays native.
LAYER_FN bool BGReconstructionEffectsCompatible(LAYER_UINT blend,LAYER_UINT bg,bool completedBackdrop)
{
    LAYER_UINT effect=(blend>>6u)&3u,first=blend&63u,second=(blend>>8u)&63u;
    bool completed=effect==1u&&(second&(1u<<bg))!=0u&&completedBackdrop;
    return (first==0u||effect==2u||effect==3u||completed)&&
        (second==0u||second==63u||completed);
}

LAYER_FN LAYER_UINT LayerOrderKey(LAYER_UINT layer, LAYER_UINT priority)
{
    return priority * 5u + (layer == 4u ? 0u : layer + 1u);
}
LAYER_FN LAYER_UINT LayerAtOrder(LAYER_UINT order)
{
    return order % 5u == 0u ? 4u : order % 5u - 1u;
}

LAYER_FN bool HasLowerBackground(LAYER_UINT visible,LAYER_UINT priorities,LAYER_UINT background)
{
    LAYER_UINT key=LayerOrderKey(background,(priorities>>(background*2u))&3u);
    for(LAYER_UINT other=0u;other<4u;++other)
        if((visible&(1u<<other))!=0u&&LayerOrderKey(other,(priorities>>(other*2u))&3u)>key)return true;
    return false;
}
LAYER_FN bool HasEqualBackdropTargetMembership(LAYER_UINT targetMask,LAYER_UINT background)
{
    return ((targetMask>>background)&1u)==((targetMask>>5u)&1u);
}
LAYER_FN bool AllowsConstantBackdropComposition(LAYER_UINT first,LAYER_UINT second,
    LAYER_UINT effect,LAYER_UINT brightness,bool resolvedTextBlend,LAYER_UINT enabledLayers)
{
    // BLDCNT can select a foreground BG before the layer is enabled. It
    // cannot initiate a blend yet. Keep OBJ and backdrop targets conservative.
    // Callers still prove equal target membership and ordering for the rear
    // BG and backdrop, including when a translucent OBJ forces a blend.
    if (effect==1u && (first & (enabledLayers | 0x30u))==0u)
        return true;
    bool bright=(effect==2u||effect==3u)&&brightness>0u;
    return ((first==0u||bright)&&(second==0u||second==63u)) || (effect==1u&&resolvedTextBlend);
}

// The exposed scene has two leading BG/backdrop candidates and at most one
// selected OBJ. Return their slot indices (0,1,2) packed first/second. A later
// OAM winner replaces the OBJ candidate; it never becomes another DS layer.
LAYER_FN LAYER_UINT SelectExposedLayerPair(LAYER_UINT backgroundFirst,
    LAYER_UINT backgroundSecond, LAYER_UINT object)
{
    return object < backgroundFirst ? 2u : object < backgroundSecond ? (2u<<8u) : (1u<<8u);
}

// For paths excluding ordinary OBJ from the reconstructed layer stack:
// equal-priority OBJ is above BG, but a lower opaque OBJ could become an
// unavailable exposed operand. Complete-layer compositors do not need this
// exclusion proof; their ordered OBJ winner is already available.
LAYER_FN bool OBJColorPrioritiesAboveBGs(LAYER_UINT objPriorities,LAYER_UINT backgrounds,LAYER_UINT priorities)
{
    for(LAYER_UINT bg=0u;bg<4u;++bg)
        if((backgrounds&(1u<<bg))!=0u &&
           (objPriorities&15u&~((1u<<(((priorities>>(bg*2u))&3u)+1u))-1u))!=0u)return false;
    return true;
}

// Special types: 0 ordinary, 1 Direct3D, 2 translucent OBJ, 3 bitmap OBJ.
// Special alpha blending ignores window effect permission. Only the first two
// visible layers participate; the underlay's effect is not applied recursively.
LAYER_FN LayerColorEffectIntent ResolveLayerColorEffect(LAYER_UINT firstMask, LAYER_UINT secondMask,
    LAYER_UINT special, LAYER_UINT alpha, LAYER_UINT blend, LAYER_UINT mode,
    LAYER_UINT eva, LAYER_UINT evb, LAYER_UINT evy, bool windowEffects)
{
    if (special != 0u && (blend & (secondMask << 8u)) != 0u)
    {
        if (special == 1u) return LAYER_EFFECT(4u, 0u, 0u);
        if (special == 3u) return LAYER_EFFECT(1u, alpha, 16u - alpha);
        return LAYER_EFFECT(1u, eva, evb);
    }
    if (!windowEffects || (blend & firstMask) == 0u) return LAYER_EFFECT(0u, 0u, 0u);
    if (mode == 1u)
        return (blend & (secondMask << 8u)) != 0u ? LAYER_EFFECT(1u, eva, evb) : LAYER_EFFECT(0u, 0u, 0u);
    return LAYER_EFFECT(mode, evy, 0u);
}

LAYER_FN LAYER_UINT LayerColorEffect(LAYER_UINT firstMask, LAYER_UINT secondMask,
    LAYER_UINT special, LAYER_UINT alpha, LAYER_UINT blend, LAYER_UINT mode,
    LAYER_UINT eva, LAYER_UINT evb, LAYER_UINT evy, bool windowEffects)
{
    LayerColorEffectIntent effect = ResolveLayerColorEffect(firstMask, secondMask, special, alpha,
        blend, mode, eva, evb, evy, windowEffects);
    return effect.Mode | (effect.EVA << 8u) | (effect.EVB << 16u);
}

LAYER_FN LAYER_UINT LayerTagMask(LAYER_UINT tag)
{
    return (tag & 128u) != 0u ? 16u : (tag & 64u) != 0u ? 1u : tag;
}
LAYER_FN LAYER_UINT LayerTagSpecial(LAYER_UINT tag)
{
    return (tag & 128u) != 0u ? ((tag & 64u) != 0u ? 3u : 2u) : (tag & 64u) != 0u ? 1u : 0u;
}
// Native ordinary-layer intent, independent of textures and GPU resources.
struct NativeLayerPair
{
    LAYER_UINT First, Second, FirstKey, SecondKey;
};
LAYER_FN NativeLayerPair InsertNativeLayer(NativeLayerPair pair,LAYER_UINT color,
    LAYER_UINT layer,LAYER_UINT priority)
{
    if ((color >> 24u) == 0u) return pair;
    LAYER_UINT key=LayerOrderKey(layer,priority);
    if (key < pair.FirstKey)
    {
        pair.Second=pair.First;pair.SecondKey=pair.FirstKey;
        pair.First=color;pair.FirstKey=key;
    }
    else if (key < pair.SecondKey) { pair.Second=color;pair.SecondKey=key; }
    return pair;
}
LAYER_FN LAYER_UINT NativeLayerMetadata(NativeLayerPair pair,LAYER_UINT windows,
    LAYER_UINT blend,LAYER_UINT factors)
{
    LAYER_UINT tag=pair.First>>24u,secondTag=pair.Second>>24u;
    LAYER_UINT first=LayerTagMask(tag),second=LayerTagMask(secondTag),special=LayerTagSpecial(tag);
    LAYER_UINT p1=first==32u?4u:pair.FirstKey/5u,p2=second==0u||second==32u?4u:pair.SecondKey/5u;
    LAYER_UINT brightness = (factors >> 16u) & 31u;
    LAYER_UINT effect=LayerColorEffect(first,second,special,tag&31u,blend,(blend>>6u)&3u,
        factors&31u,(factors>>8u)&31u,brightness,(windows&32u)!=0u)&7u;
    // The hybrid selector uses this flag to decide which layer supplies an edge.
    if ((effect == 2u || effect == 3u) && brightness == 0u)
        effect = 0u;
    LAYER_UINT flags=(windows&1u)|((windows&32u)!=0u?2u:0u)|(effect<<2u);
    return first|(second<<8u)|((special|(p1<<2u)|(p2<<5u))<<16u)|(flags<<24u);
}

#ifndef __cplusplus
vec3 DiagnosticLayerColor(int mask, int special)
{
    if (special == 1) return vec3(1.0, 0.0, 1.0);
    if (mask == 1) return vec3(1.0, 0.35, 0.2);
    if (mask == 2) return vec3(0.2, 1.0, 0.2);
    if (mask == 4) return vec3(0.2, 0.7, 1.0);
    if (mask == 8) return vec3(1.0, 0.75, 0.2);
    if (mask == 16) return vec3(1.0, 1.0, 0.2);
    if (mask == 32) return vec3(0.6);
    return vec3(1.0);
}

vec3 DiagnosticSourceColor(int mask, int special, bool filtered, bool captured)
{
    if (captured) return vec3(0.0, 1.0, 1.0);
    vec3 tint = DiagnosticLayerColor(mask, special);
    if (mask == 16 && filtered) return vec3(0.6, 1.0, 0.0);
    if (special != 1 && mask > 0 && mask < 16 && !filtered)
        return mix(tint, vec3(1.0, 0.0, 0.0), 0.65);
    return tint;
}

vec3 ApplyDiagnosticTint(vec3 color, vec3 tint)
{
    float luma = dot(color, vec3(0.299, 0.587, 0.114));
    return mix(color * 0.2, tint * max(luma, 0.35), 0.85);
}

// Keep semantic material equations separate from visual polygon coverage.
// Both APIs complete the selected native scene before applying this weight.
ivec4 ResolveSplit3DCoverage(ivec4 first, ivec4 second, ivec4 result,
    uint firstMask, uint secondMask, uint effect, float firstCoverage,
    float secondCoverage, bool sharpen)
{
    bool top = firstMask == 1u && effect != 2u && effect != 3u;
    bool below = secondMask == 1u && effect != 0u;
    if (!top && !below) return result;
    float coverage = clamp(top ? firstCoverage : secondCoverage, 0.0, 1.0);
    if (sharpen) coverage = smoothstep(0.20, 0.50, coverage);
    vec4 mixed = mix(vec4(top ? second : first), vec4(result), coverage);
    return ivec4(clamp(mixed + vec4(0.5), vec4(0.0), vec4(63.0)));
}

// A fractional OBJ exposes another completed DS scene. Retain full precision
// between scenes and quantize only after the uncovered area is exhausted.
float ExposedOBJCoverage(uint objectKey, uint backgroundKey, float coverage)
{
    return objectKey < backgroundKey ? coverage : 1.0;
}

void AccumulateOBJScene(inout vec3 rgb, inout float remaining, vec3 completed, float coverage)
{
    rgb += remaining * coverage * completed;
    remaining *= 1.0 - coverage;
}

// Complete the selected DS winner and the exposed winner before this mix.
// This is presentation coverage, independent of semantic/native ownership.
ivec4 ResolvePresentationCoverage(ivec4 underlay, ivec4 color, float coverage)
{
    vec4 mixed = mix(vec4(underlay), vec4(color), clamp(coverage, 0.0, 1.0));
    return ivec4(clamp(mixed + vec4(0.5), vec4(0.0), vec4(63.0)));
}
#endif

#undef LAYER_EFFECT
#undef LAYER_UINT
#undef LAYER_FN
#ifdef __cplusplus
}
#endif
#endif
