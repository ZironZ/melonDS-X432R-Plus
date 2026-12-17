// SPDX-License-Identifier: GPL-3.0-or-later
// Only the colour compositor uses this list. Guest OBJ selection still has one winner.
uniform sampler2D StackArtwork;
uniform ivec4 uStackSources[128]; // OAM index, joined artwork X/Y, packed dimensions
uniform ivec4 uStackBounds;
uniform ivec4 uStackSettings; // count, artwork scale, linear RGB, alpha reconstruction

bool StackMemberAt(int index, ivec2 native)
{
    ivec2 delta = native - uOAM[index].Position;
    delta.y &= 255;
    return all(greaterThanEqual(delta, ivec2(0))) && all(lessThan(delta, uOAM[index].BoundSize));
}

vec4 StackArtworkAt(ivec4 source, vec2 screen)
{
    int i = source.x;
    vec2 delta = screen - vec2(uOAM[i].Position);
    delta.y = mod(delta.y, 256.0);
    if (any(lessThan(delta, vec2(0))) || any(greaterThanEqual(delta, vec2(uOAM[i].BoundSize))))
        return vec4(0);
    vec4 m = vec4(uRotscale[uOAM[i].Rotscale]) / 256.0;
    vec2 local = (delta - vec2(uOAM[i].BoundSize) * 0.5) * mat2(m.xy, m.zw) + vec2(uOAM[i].Size) * 0.5;
    if (any(lessThan(local, vec2(0))) || any(greaterThanEqual(local, vec2(uOAM[i].Size))))
        return vec4(0);
    ivec2 origin = ivec2(i & 15, i >> 4) * (64 * uStackSettings.y);
    ivec4 region = ivec4(source.yz, source.w & 65535, source.w >> 16);
    return SampleCachedOBJArtwork(StackArtwork, origin, region, uOAM[i].Size, local,
                                  uStackSettings.y, uStackSettings.z != 0, uStackSettings.w);
}

bool ResolveAffineStack(ivec2 coord, bool supersampled, vec4 layers[6], uint windows, ivec3 backdrop, out vec3 result)
{
    ivec2 native = coord / uScaleFactor;
    int hits = 0;
    for (int s = 0; s < uStackSettings.x; ++s)
    {
        int i = uStackSources[s].x;
        if (!StackMemberAt(i, native)) continue;
        // Unsupported source material keeps the established compositor for this pixel.
        if (uOAM[i].Mosaic || uOAM[i].Type >= 3 || uStackSources[s].w == 0) return false;
        ++hits;
    }
    if (hits < 2) return false;

    uint keys[2]; keys[0] = 20u; keys[1] = 21u;
    ivec4 bg[2]; bg[0] = ivec4(backdrop, 0); bg[1] = ivec4(0);
    int masks[2]; masks[0] = 32; masks[1] = 0;
    for (int b = 0; b < 4; ++b)
    {
        if ((windows & (1u << b)) == 0u || layers[b].a == 0.0) continue;
        if ((b == 0 && gEnable3D) ||
            (layers[b].a < 1.0 && (UseBilinearAffineBGPresentation(b) || UseAnyEnhancedTextBGPresentation(b))))
            return false;
        uint key = LayerOrderKey(uint(b), uint(gBGPrio[b]));
        int slot = key < keys[0] ? 0 : 1;
        if (key >= keys[slot]) continue;
        if (slot == 0) { keys[1] = keys[0]; masks[1] = masks[0]; bg[1] = bg[0]; }
        keys[slot] = key; masks[slot] = 1 << b;
        bg[slot] = ivec4(layers[b] * 255.0) >> ivec4(2,2,2,3);
    }
    vec4 ordinary = texelFetch(NativeOrdinaryOBJLayerTex, ivec3(native, 0), 0);
    vec4 flags = texelFetch(NativeOrdinaryOBJLayerTex, ivec3(native, 1), 0);
    vec4 coverage = texelFetch(NativeOrdinaryOBJLayerTex, ivec3(native, 2), 0);
    MergeResolvedOrdinaryOBJ(coord, ordinary, flags, coverage);
    int ordinaryKey = ordinary.a > 0.0 && coverage.r > 0.0 ?
        int(flags.a * 255.0 + 0.5) * 128 + int(coverage.b * 255.0 + 0.5) : 512;
    bool effects = (windows & 32u) != 0u;
    vec3 background = vec3(ResolveExposedWinner(bg[0], masks[0], 0, bg[1], masks[1], effects).rgb);
    result = vec3(0);
    int samples = supersampled ? 4 : 1;
    for (int t = 0; t < samples; ++t)
    {
        vec2 phase = supersampled ? vec2(0.25) + vec2(t & 1, t >> 1) * 0.5 : vec2(0.5);
        vec2 pos = (vec2(coord) + phase) / float(uScaleFactor);
        int next = 0, ordinaryOrder = ordinaryKey;
        float remaining = 1.0;
        vec3 rgb = vec3(0);
        while (remaining > 0.0 && (next < uStackSettings.x || ordinaryOrder < 512))
        {
            int key = 512;
            ivec4 source = ivec4(0);
            if (next < uStackSettings.x)
            {
                source = uStackSources[next];
                key = uOAM[source.x].BGPrio * 128 + source.x;
            }
            int mode;
            ivec4 color;
            float alpha;
            if (ordinaryOrder < key)
            {
                key = ordinaryOrder; ordinaryOrder = 512;
                color = ivec4(ordinary * 255.0) >> ivec4(2,2,2,3);
                mode = int(flags.r * 255.0 + 0.5);
                alpha = coverage.r;
            }
            else
            {
                // An identity-phase affine may also appear in the resolved
                // ordinary surface. Its artwork still has only one OAM owner.
                if (ordinaryOrder == key) ordinaryOrder = 512;
                ++next;
                vec4 art = StackArtworkAt(source, pos);
                if (art.a <= 0.0) continue;
                color = ivec4(ivec3(art.rgb * 255.0 + 0.5) >> 2, uOAM[source.x].PalOffset);
                mode = uOAM[source.x].OBJMode;
                alpha = art.a;
            }
            uint objectKey = LayerOrderKey(4u, uint(key / 128));
            uint pair = SelectExposedLayerPair(keys[0], keys[1], objectKey);
            ivec4 scene;
            if ((pair & 255u) == 2u)
                scene = ResolveExposedWinner(color, 16, mode == 0 ? 0 : (mode == 1 ? 2 : 3), bg[0], masks[0], effects);
            else if ((pair >> 8u) == 2u)
                scene = ResolveExposedWinner(bg[0], masks[0], 0, color, 16, effects);
            else
                scene = ivec4(background, 0);
            AccumulateOBJScene(rgb, remaining, vec3(scene.rgb), ExposedOBJCoverage(objectKey, keys[0], alpha));
        }
        result += rgb + remaining * background;
    }
    result = floor(result / float(samples) + 0.5);
    return true;
}
