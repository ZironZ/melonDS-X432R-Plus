// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VRAMUploadSnapshot.h"
namespace melonDS
{
// Preserve the OpenGL adapter name while sharing snapshot semantics.
using GLBGVRAMUploadCache = VRAMUploadSnapshot;
}
