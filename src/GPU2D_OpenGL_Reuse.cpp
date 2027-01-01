// SPDX-License-Identifier: GPL-3.0-or-later
#include "GPU2D_OpenGL.h"
#include "GPU_OpenGL.h"
#include <algorithm>
#include <type_traits>

namespace melonDS
{
template<typename T>
static void AppendInput(std::vector<u8>& bytes, const T& value)
{
    static_assert(std::is_trivially_copyable_v<T>);
    const auto* begin = reinterpret_cast<const u8*>(&value);
    bytes.insert(bytes.end(), begin, begin + sizeof(value));
}

u64 GLRenderer2D::FinishInputSnapshot(InputHistory& history)
{
    if (!history.Revision || history.Bytes != InputScratch)
    {
        history.Bytes.swap(InputScratch);
        history.Revision = ++InputSequence;
    }
    return history.Revision;
}

bool GLRenderer2D::AppendSpriteInputs(const u32* members)
{
    AppendInput(InputScratch, SpriteConfig.uVRAMMask);
    AppendInput(InputScratch, SpriteUseMosaic);
    if (SpriteUseMosaic)
        AppendInput(InputScratch, SpriteScanlineConfig);
    for (int i = 0; i < NumSprites; ++i)
    {
        if (members && !(members[i >> 5] & (1u << (i & 31))))
            continue;
        const auto& sprite = SpriteConfig.uOAM[i];
        if (sprite.Type > 2) return false; // Samples a mutable display capture.
        AppendInput(InputScratch, i);
        AppendInput(InputScratch, SpriteOAMIndex[i]);
        AppendInput(InputScratch, sprite);
        if (sprite.Rotscale < 32)
            AppendInput(InputScratch, SpriteConfig.uRotscale[sprite.Rotscale]);
    }
    if (NumSprites)
        AppendInput(InputScratch, SpriteSourceGeneration);
    return true;
}

void GLRenderer2D::RecordSpriteRows(bool native, int first, int end, bool ordinary, int filter)
{
    const unsigned plane = native ? 0 : 1;
    auto& rows = SpriteInputRows[plane];
    if (first < 0 || end > static_cast<int>(rows.size()))
    {
        rows.fill(0);
        return;
    }
    if (end <= first) return;
    u64 revision = 0;
    if (ordinary && WholeSceneScaleRequested && ScaleFactor > 1)
    {
        InputScratch.clear();
        AppendInput(InputScratch, filter);
        AppendInput(InputScratch, AffineAlpha);
        if (AppendSpriteInputs(nullptr))
            revision = FinishInputSnapshot(SpriteInputHistory[plane]);
    }
    std::fill(rows.begin() + first, rows.begin() + end, revision);
}

u64 GLRenderer2D::CompositorInputRevision(bool foreground, int first, int end)
{
    if (first != 0 || end != 192 || BitmapRowRendering || ForcedBlank || !UnitEnabled ||
        ScaleFactor <= 1 || WholeSceneDebugPoison.Source3D)
        return 0;

    InputScratch.clear();
    AppendInput(InputScratch, CompositorConfig);
    AppendInput(InputScratch, LayerConfig);
    AppendInput(InputScratch, ScanlineConfig);
    const auto& sprites = SpriteInputRows[foreground ? 1 : 0];
    if (std::find(sprites.begin(), sprites.end(), 0) != sprites.end()) return 0;
    AppendInput(InputScratch, sprites);

    for (int layer = 0; layer < 4; ++layer)
    {
        if (!(LayerEnable & (1u << layer))) continue;
        if (!layer && (DispCnt & 8) && (foreground || !GPU2D.Num))
        {
            // The native layer filter binds transparent BG0. The foreground
            // pass reads the current high-resolution raster at the same slot.
            if (foreground)
            {
                if (!Parent.Output3DSerial) return 0;
                AppendInput(InputScratch, Parent.Display3DTexture());
                AppendInput(InputScratch, Parent.Output3DSerial);
            }
            continue;
        }
        if (LayerConfig.uBGConfig[layer].Type >= 7) return 0;
        const auto tex = std::find(std::begin(AllBGLayerTex), std::end(AllBGLayerTex), BGLayerTex[layer]);
        if (tex == std::end(AllBGLayerTex)) return 0;
        const auto revision = BGTextureRevisions[tex - AllBGLayerTex];
        if (!revision) return 0;
        AppendInput(InputScratch, revision);
    }
    if (foreground)
    {
        AppendInput(InputScratch, ScaleFactor);
        AppendInput(InputScratch, WholeSceneHighResLayerFilterMode());
        AppendInput(InputScratch, WholeSceneHighResLayerFilterNoWrap());
        AppendInput(InputScratch, WholeSceneScaleDebugTint);
    }
    return FinishInputSnapshot(CompositorInputHistory[foreground ? 1 : 0]);
}
}
