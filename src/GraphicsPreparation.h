// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <functional>

namespace melonDS
{
// The frontend can observe shader creation on its own emulation thread.
// Other instances, build tools and renderer tests do not share this callback.
inline std::function<void()>& GraphicsPreparationCallback()
{
    static thread_local std::function<void()> callback;
    return callback;
}

inline void NotifyGraphicsPreparation()
{
    if (auto& callback = GraphicsPreparationCallback()) callback();
}
}
