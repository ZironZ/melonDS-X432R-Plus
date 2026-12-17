// Copyright 2016-2026 melonDS team
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace melonDS::ComputeInterpolation
{

inline constexpr char XSpanFactorShader[] = R"(
int CalcYFactorXShift(XSpanSetup span, int x, int factorShift)
{
    x -= span.X0;

    if (span.X0 != span.X1)
    {
        uint numLo = uint(x) * uint(span.W0);
        uint numHi = 0U;
        numHi |= numLo >> (32U-uint(factorShift));
        numLo <<= uint(factorShift);

        uint den = uint(x) * uint(span.W0) + uint(span.X1 - span.X0 - x) * uint(span.W1);

        if (den == 0)
            return 0;
        else
            return int(Div64_32_32(numHi, numLo, den));
    }
    else
    {
        return 0;
    }
}

int CalcYFactorX(XSpanSetup span, int x)
{
    return CalcYFactorXShift(span, x, YFactorShift);
}
)";

inline constexpr char YSpanFactorShader[] = R"(
int CalcYFactorYShift(YSpanSetup span, int i, int factorShift)
{
    /*
        maybe it would be better to do use a 32x32=64 multiplication?
    */
    uint numLo = uint(abs(i)) * uint(span.W0n);
    uint numHi = 0U;
    numHi |= numLo >> (32U-uint(factorShift));
    numLo <<= uint(factorShift);

    uint den = uint(abs(i)) * uint(span.W0d) + uint(abs(span.I1 - span.I0 - i)) * span.W1d;

    if (den == 0)
    {
        return 0;
    }
    else
    {
        return int(Div64_32_32(numHi, numLo, den));
    }
}


int CalcYFactorY(YSpanSetup span, int i)
{
    return CalcYFactorYShift(span, i, YFactorShift);
}
)";

inline constexpr char AttributePerspectiveShader[] = R"(
int InterpolateAttrPerspShift(int y0, int y1, int ifactor, int factorShift)
{
    if (y0 == y1)
        return y0;

    if (y0 < y1)
        return y0 + (((y1-y0) * ifactor) >> factorShift);
    else
        return y1 + (((y0-y1) * ((1<<factorShift)-ifactor)) >> factorShift);
}

int InterpolateAttrPersp(int y0, int y1, int ifactor)
{
    return InterpolateAttrPerspShift(y0, y1, ifactor, YFactorShift);
}
)";

}
