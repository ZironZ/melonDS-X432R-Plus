#version 140

uniform usampler2D VRAMTex;
uniform sampler2D PalTex;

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

uniform int uCurBG;

smooth in vec2 fTexcoord;

out vec4 oColor;
out vec4 oMeta;

vec4 EncodeSourceMeta(int sourceType, int sourceID)
{
    return vec4(float(sourceType & 0xFF),
                float(sourceID & 0xFF),
                float((sourceID >> 8) & 0xFF),
                float((sourceID >> 16) & 0xFF)) / 255.0;
}

vec4 GetBGPalEntry(int layer, int pal, int id)
{
    ivec2 coord = ivec2(id, uBGConfig[layer].PalOffset + pal);
    vec4 col = texelFetch(PalTex, coord, 0);
    col.rgb *= (62.0/63.0);
    col.g += (col.a * 1.0/63.0);
    return col;
}

int readBGByte(int engine, int addr)
{
    ivec2 coord = ivec2(addr & 0x3FF, (addr >> 10) & uVRAMMask);
    return int(texelFetch(VRAMTex, coord, 0).r);
}

// SHARED_BG_SOURCE_TEXEL

vec4 GetBGLayerPixel(int layer, ivec2 coord, out vec4 meta)
{
    sBGConfig cfg = uBGConfig[layer];
    ivec3 sampleData = sampleBGSource(0, coord, cfg.Size, cfg.Type, cfg.MapOffset, cfg.TileOffset, cfg.PalOffset != 0);
    meta = EncodeSourceMeta(cfg.Type + 1, 0);
    vec3 rgb;
    if (cfg.Type == 5)
        rgb = vec3((ivec3(sampleData.x) >> ivec3(0,5,10)) & 31) * (2.0/63.0);
    else
        rgb = GetBGPalEntry(layer, sampleData.y, sampleData.x).rgb;
    return vec4(rgb, float(sampleData.z));
}

void main()
{
    oColor = GetBGLayerPixel(uCurBG, ivec2(fTexcoord), oMeta);
}
