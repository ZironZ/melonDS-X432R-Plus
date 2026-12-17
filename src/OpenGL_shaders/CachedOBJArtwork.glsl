// SPDX-License-Identifier: GPL-3.0-or-later
struct sOAM
{
    ivec2 Position;
    bvec2 Flip;
    ivec2 Size;
    ivec2 BoundSize;
    int OBJMode;
    int Type;
    int PalOffset;
    int TileOffset;
    int TileStride;
    int Rotscale;
    int BGPrio;
    bool Mosaic;
};

layout(std140) uniform ubSpriteConfig
{
    int uVRAMMask;
    ivec4 uRotscale[32];
    sOAM uOAM[128];
};

// The member rectangle and the joined artwork rectangle have different edges.
// RGB and coverage can also use different interpolation settings.
vec4 SampleCachedOBJArtwork(sampler2D atlas, ivec2 origin, ivec4 region,
                            ivec2 memberSize, vec2 local, int scale,
                            bool linearRGB, int alphaMode)
{
    vec2 pos = local * float(scale);
    ivec2 offset = origin + region.xy * scale;
    ivec2 last = origin + region.zw * scale - 1;
    ivec2 nearest = clamp(ivec2(pos), ivec2(0), memberSize * scale - 1);
    bool linearAlpha = alphaMode < 0 ? linearRGB : (alphaMode != 0 && alphaMode != 4);
    vec4 point = vec4(0), filtered = vec4(0);
    if (!linearRGB || !linearAlpha)
        point = texelFetch(atlas, clamp(offset + nearest, origin, last), 0);
    if (linearRGB || linearAlpha)
    {
        ivec2 base = offset + ivec2(floor(pos - 0.5));
        vec2 f = fract(pos - 0.5);
        filtered = mix(mix(texelFetch(atlas, clamp(base, origin, last), 0),
                           texelFetch(atlas, clamp(base + ivec2(1, 0), origin, last), 0), f.x),
                       mix(texelFetch(atlas, clamp(base + ivec2(0, 1), origin, last), 0),
                           texelFetch(atlas, clamp(base + ivec2(1), origin, last), 0), f.x), f.y);
    }
    float alpha = linearAlpha ? filtered.a : point.a;
    if (!linearAlpha && alphaMode >= 0 && any(notEqual(ivec2(floor(pos)), nearest)))
        alpha = texelFetch(atlas, clamp(offset + ivec2(floor(pos)), origin, last), 0).a;
    return vec4(linearRGB ? filtered.rgb : point.rgb, alpha);
}
