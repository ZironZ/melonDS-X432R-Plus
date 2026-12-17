// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
namespace melonDS {
// Span buffers and interpolation primitives are supplied by each backend.
// Derivatives use only neighboring spans that actually cover this pixel.
inline constexpr const char* ComputeTextureGradientShader=R"(
vec2 EvaluateTextureUV(Polygon polygon, XSpanSetup span, int x)
{
    int u, v;
    if (span.X0 == span.X1)
    {
        u = span.TexcoordU0;
        v = span.TexcoordV0;
    }
    else
    {
        int factorShift = YFactorShift;
        if (UseHighPrecisionTextureCoordinates(polygon))
            factorShift = TextureYFactorShift;
        int ifactor = CalcYFactorXShift(span, x, factorShift);
        int idiff = span.X1 - span.X0;
        int i = x - span.X0;
        if ((span.Flags & XSpanSetup_Linear) == 0U)
        {
            u = InterpolateAttrPerspShift(span.TexcoordU0, span.TexcoordU1, ifactor, factorShift);
            v = InterpolateAttrPerspShift(span.TexcoordV0, span.TexcoordV1, ifactor, factorShift);
        }
        else
        {
            u = InterpolateAttrLinear(span.TexcoordU0, span.TexcoordU1, i, span.XRecip, idiff);
            v = InterpolateAttrLinear(span.TexcoordV0, span.TexcoordV1, i, span.XRecip, idiff);
        }
    }

    return vec2(ivec2(u, v)) * vec2(1.0 / 16.0) * InvTextureSize;
}

vec2 EvaluateTextureGradientX(Polygon polygon, XSpanSetup span, int x, vec2 baseUV)
{
    bool hasPrev = x > min(span.X0, span.X1);
    bool hasNext = x < max(span.X0, span.X1);

    if (hasPrev && hasNext)
    {
        vec2 prevUV = EvaluateTextureUV(polygon, span, x - 1);
        vec2 nextUV = EvaluateTextureUV(polygon, span, x + 1);
        return 0.5 * (nextUV - prevUV);
    }
    if (hasNext)
        return EvaluateTextureUV(polygon, span, x + 1) - baseUV;
    if (hasPrev)
        return baseUV - EvaluateTextureUV(polygon, span, x - 1);
    return vec2(0.0);
}

vec2 EvaluateTextureGradientY(Polygon polygon, ivec2 position, vec2 baseUV)
{
    int row = position.y - polygon.YTop;
    bool hasNext = position.y + 1 < polygon.YBot;
    bool hasPrev = row > 0;
    bool nextCoversX = false;
    bool prevCoversX = false;
    XSpanSetup nextSpan;
    XSpanSetup prevSpan;

    if (hasNext)
    {
        nextSpan = XSpanSetups[polygon.FirstXSpan + row + 1];
        nextCoversX = SpanContainsX(nextSpan, position.x);
    }
    if (hasPrev)
    {
        prevSpan = XSpanSetups[polygon.FirstXSpan + row - 1];
        prevCoversX = SpanContainsX(prevSpan, position.x);
    }

    if (nextCoversX && prevCoversX)
    {
        vec2 nextUV = EvaluateTextureUV(polygon, nextSpan, position.x);
        vec2 prevUV = EvaluateTextureUV(polygon, prevSpan, position.x);
        return 0.5 * (nextUV - prevUV);
    }
    if (nextCoversX)
    {
        return EvaluateTextureUV(polygon, nextSpan, position.x) - baseUV;
    }
    if (prevCoversX)
    {
        return baseUV - EvaluateTextureUV(polygon, prevSpan, position.x);
    }
    return vec2(0.0);
}

)";
}
