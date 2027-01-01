#version 140

#ifdef FILTERABLE_TEXTURE_CACHE
uniform sampler2DArray CurTexture;
#else
uniform usampler2DArray CurTexture;
#endif
uniform sampler2DArray Capture128Texture;
uniform sampler2DArray Capture256Texture;
uniform vec4 uTextureNormalize;
uniform int uBinaryAlphaTexture;
uniform float uWideMaskScale;

layout(std140) uniform uConfig
{
    vec2 uScreenSize;
    int uDispCnt;
    vec4 uToonColors[32];
    vec4 uEdgeColors[8];
    vec4 uFogColor;
    float uFogDensity[34];
    int uFogOffset;
    int uFogShift;
};

vec2 WideMaskPoint()
{
    return gl_FragCoord.xy / uWideMaskScale - (uScreenSize / uWideMaskScale - vec2(256,192)) * 0.5;
}

uniform int uRenderMode; // 0=opaque 1=translucent 2=shadowmask

smooth in vec4 fColor;
smooth in vec2 fTexcoord;
flat in vec4 fTexcoordInsetBounds;
flat in ivec3 fPolygonAttr;
flat in int fTexRepeat;
flat in int fForceNearestTexture;

#ifdef WBuffer
smooth in float fZ;
#endif

out vec4 oColor;
out vec4 oAttr;

int WrapNearestCoord(float scaledCoord, int size, bool repeat, bool mirror)
{
    int coord = int(floor(scaledCoord));
    if (repeat)
    {
        if (mirror)
        {
            int period = size * 2;
            coord = coord % period;
            if (coord < 0)
                coord += period;
            if (coord >= size)
                coord = period - 1 - coord;
        }
        else
        {
            coord = coord % size;
            if (coord < 0)
                coord += size;
        }
    }
    else
    {
        coord = clamp(coord, 0, size - 1);
    }
    return coord;
}

ivec2 WrapNearestTexelCoord(vec2 texcoord, ivec2 texSize)
{
    return ivec2(
        WrapNearestCoord(texcoord.x * float(texSize.x), texSize.x, (fTexRepeat & 1) != 0, (fTexRepeat & 4) != 0),
        WrapNearestCoord(texcoord.y * float(texSize.y), texSize.y, (fTexRepeat & 2) != 0, (fTexRepeat & 8) != 0));
}

#ifdef FILTERABLE_TEXTURE_CACHE
vec4 SampleCachedTextureNearest(vec3 texcoord)
{
    ivec2 texSize = textureSize(CurTexture, 0).xy;
    ivec2 texelCoord = WrapNearestTexelCoord(texcoord.xy, texSize);
    return texelFetch(CurTexture, ivec3(texelCoord, int(texcoord.z)), 0) * (255.0 / uTextureNormalize);
}

vec4 SampleCachedTexture(vec3 texcoord)
{
    vec2 dx = dFdx(texcoord.xy);
    vec2 dy = dFdy(texcoord.xy);
#ifdef MANUAL_AF_TAPS
    bool transition = (fPolygonAttr.x & (1 << 12)) != 0;
    vec4 inset = transition ? vec4(0.0) : fTexcoordInsetBounds;
    vec4 texel = ManualSample(CurTexture,texcoord,dx,dy,vec2(textureSize(CurTexture,0).xy),inset.xy,inset.zw);
#else
    vec4 texel = textureGrad(CurTexture,texcoord,dx,dy);
#endif
    return texel * (255.0 / uTextureNormalize);
}
#else
vec4 SampleCachedTextureNearest(vec3 texcoord)
{
    ivec2 texSize = textureSize(CurTexture, 0).xy;
    ivec2 texelCoord = WrapNearestTexelCoord(texcoord.xy, texSize);
    return vec4(texelFetch(CurTexture, ivec3(texelCoord, int(texcoord.z)), 0)) / uTextureNormalize;
}

vec4 SampleCachedTexture(vec3 texcoord)
{
    return vec4(texture(CurTexture, texcoord)) / uTextureNormalize;
}
#endif

vec4 FinalColor()
{
    vec4 col;
    vec4 vcol = fColor;
    int blendmode = (fPolygonAttr.x >> 4) & 0x3;

    if (blendmode == 2)
    {
        if ((uDispCnt & (1<<1)) == 0)
        {
            // toon
            vec3 tooncolor = uToonColors[int(vcol.r * 31)].rgb;
            vcol.rgb = tooncolor;
        }
        else
        {
            // highlight
            vcol.rgb = vcol.rrr;
        }
    }

    if (fPolygonAttr.y == 0xFFFF)
    {
        // no texture
        col = vcol;
    }
    else
    {
        vec2 texcoordXY = fTexcoord;
        if ((fPolygonAttr.x & (1 << 12)) != 0)
        {
            // Continue only the transition layer. Scenery retains its expanded
            // coordinates, and the original mask keeps its native raster path.
            vec2 halfPixel = vec2(0.5 / uWideMaskScale);
            vec2 p = clamp(WideMaskPoint(), halfPixel, vec2(256,192)-halfPixel);
            vec2 uv = (p-fTexcoordInsetBounds.xy) / (fTexcoordInsetBounds.zw-fTexcoordInsetBounds.xy);
            texcoordXY = any(lessThan(uv, vec2(0))) || any(greaterThanEqual(uv, vec2(1))) ? vec2(0) : uv;
            texcoordXY *= vec2(1 << (fPolygonAttr.x & 3), 1 << ((fPolygonAttr.x >> 2) & 3));
        }
        else if (fTexcoordInsetBounds.z > fTexcoordInsetBounds.x &&
            fTexcoordInsetBounds.w > fTexcoordInsetBounds.y)
        {
            texcoordXY = clamp(texcoordXY, fTexcoordInsetBounds.xy, fTexcoordInsetBounds.zw);
        }
        vec3 texcoord = vec3(texcoordXY, fPolygonAttr.y);
        vec4 tcol;
        if (fPolygonAttr.z == 0)
        {
            tcol = fForceNearestTexture != 0 ? SampleCachedTextureNearest(texcoord) : SampleCachedTexture(texcoord);
            if (uBinaryAlphaTexture != 0)
            {
                tcol.a = tcol.a >= 0.5 ? 1.0 : 0.0;
                if (tcol.a == 0.0)
                    tcol.rgb = vec3(0.0);
            }
        }
        else if (fPolygonAttr.z == 1)
            tcol = texture(Capture128Texture, texcoord);
        else
            tcol = texture(Capture256Texture, texcoord);

        if ((blendmode & 1) != 0)
        {
            // decal
            col.rgb = (tcol.rgb * tcol.a) + (vcol.rgb * (1.0-tcol.a));
            col.a = vcol.a;
        }
        else
        {
            // modulate
            col = vcol * tcol;
        }
    }

    if (blendmode == 2)
    {
        if ((uDispCnt & (1<<1)) != 0)
        {
            vec3 tooncolor = uToonColors[int(vcol.r * 31)].rgb;
            col.rgb = min(col.rgb + tooncolor, 1.0);
        }
    }

    return col.rgba;
}

void main()
{
    if ((fPolygonAttr.x & ((1 << 10) | (1 << 12))) != 0)
    {
        vec2 p = WideMaskPoint();
        bool native = all(greaterThanEqual(p, vec2(0))) && all(lessThan(p, vec2(256,192)));
        if (native == ((fPolygonAttr.x & (1 << 12)) != 0)) discard;
    }
    if (uRenderMode == 2)
    {
        oColor = vec4(0,0,0,1);
    }
    else
    {
        vec4 col = FinalColor();
        if (uRenderMode == 0)
        {
            // opaque pixels
            if (col.a < 30.5/31) discard;

            oAttr.r = float((fPolygonAttr.x >> 24) & 0x3F) / 63.0;
            oAttr.g = 0;
            oAttr.b = float((fPolygonAttr.x >> 15) & 0x1);
            oAttr.a = 0; // Opaque surface for optional display-only SSAO.
        }
        else
        {
            // translucent pixels
            if (col.a < 0.5/31) discard;
            if (col.a >= 30.5/31) discard;

            oAttr.b = 0;
            oAttr.a = 1;
        }

        oColor = col;
    }

#ifdef WBuffer
    gl_FragDepth = fZ;
#endif
}
