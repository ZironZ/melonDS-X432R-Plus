// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <string>
#include <string_view>

namespace melonDS::CuNNyShaders
{
// Some drivers generate very slow FP16 matrix products for Conv1..4.
// Emit four column products from the original GLSL literals, keeping one
// set of weights and the original FP32 shader/cache keys. Fall back to the
// original kernel if the generated M4(...) * sample; format changes.
inline std::string ExpandHalfProducts(const std::string& kernel)
{
    std::string_view rest = kernel;
    std::string result;
    result.reserve(kernel.size() * 3 / 2);
    for (;;)
    {
        const auto matrix = rest.find("M4(");
        if (matrix == rest.npos)
            break;
        result.append(rest.substr(0, matrix));
        rest.remove_prefix(matrix + 3);

        const auto end = rest.find(") * ");
        const auto semi = rest.find(';');
        if (end == rest.npos || semi == rest.npos || end + 4 >= semi)
            return kernel;
        const auto sample = rest.substr(end + 4, semi - end - 4);
        auto weights = rest.substr(0, end);
        for (int column = 0; column < 4; ++column)
        {
            result += column ? " + V4(" : "V4(";
            for (int row = 0; row < 4; ++row)
            {
                const auto comma = weights.find(',');
                const bool last = column == 3 && row == 3;
                if ((comma == weights.npos) != last)
                    return kernel;
                if (row) result += ',';
                result.append(weights.substr(0, comma));
                if (!last) weights.remove_prefix(comma + 1);
            }
            result += ") * ";
            result += sample;
            result += '.';
            result += "xyzw"[column];
        }
        rest.remove_prefix(semi);
    }
    result += rest;
    return result;
}
}
