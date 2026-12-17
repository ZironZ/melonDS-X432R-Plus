// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PokemonGen5.h"
#include "../WideMelon.h"
#include "../NDS.h"
#include "../Platform.h"

namespace melonDS::WideGamePatches
{
static void OnPokemonMapEntry(NDS& nds, const VisibilityProfile& profile, u32 address)
{
    // The RAM mask latches the choice at boot. Confirm the cartridge and
    // overlay instruction signature again before touching guest memory.
    const auto* layout = std::get<const PokemonWideMap::Layout*>(profile.Fix);
    auto read = [&nds](u32 a) { return nds.ARM9Read32(a); };
    auto write = [&nds](u32 a, u32 value) { nds.ARM9Write32(a, value); };
    if (address == layout->Format.AppInit)
    {
        if (!layout->MatchesAppInit(read) || read(layout->HeapSetup+8) != layout->Format.BaseHeap ||
            nds.ARM9.PU_Region[1] != 0x0200002B) return;
        nds.ARM9.CP15Write(0x610, 0x0200002D);
        write(0x027FFDA0, 0x02400000); // NitroSDK main arena low/high
        write(0x027FFDC4, 0x027E0000);
        write(layout->HeapSetup+8, layout->Format.BaseHeap + PokemonWideMap::ExtraHeap);
        Platform::Log(Platform::LogLevel::Info, "%s: expanded main arena for wider maps\n", profile.Name);
    }
    else if (address == layout->SizeHeap &&
             layout->MatchesFieldOverlay(read) && PokemonWideMap::WidenTable(*layout,
                 PokemonWideMap::GridForView(WideMelon::Width(), WideMelon::Height()), read, write))
        Platform::Log(Platform::LogLevel::Info, "%s: loaded wider field map configuration\n", profile.Name);
}

ThumbHooks PokemonMapHooks(const PokemonWideMap::Layout& layout)
{
    auto enabledAtBoot = [] {
        return WideMelon::GameFixes && WideMelon::LoadWiderMaps &&
               WideMelon::SelectedMethod == WideMelon::Renderer && WideMelon::Enabled();
    };
    return {layout.ThumbEntries.data(), layout.ThumbEntries.size(), ExpandedDSRAMMask, enabledAtBoot, OnPokemonMapEntry};
}
}
