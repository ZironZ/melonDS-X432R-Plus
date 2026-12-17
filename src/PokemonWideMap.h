// Based on FullDex frontend/bw2map.h (e0de2649). Regional hook addresses from tools/regions
// and tools/versions/IRAS.txt, heap and table metadata from tools/regions/profiles.json, field overlay 21 (BW) or 36 (B2W2).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"
#include <algorithm>
#include <array>

namespace melonDS::PokemonWideMap
{
constexpr u32 ExtraHeap = 0x180000;

struct Grid { u32 Columns, Rows; };
constexpr Grid LegacyGrid{3, 2};

// Use the resolved DS viewport (aspect and FOV together). These are streaming
// margins; the ground visible through each game's camera varies by scene.
constexpr Grid GridForView(int width, int height)
{
    // At 768x576 Nuvema loses even its central buildings with a 3x3 window.
    // Prefer depth for tall, narrow views and width for larger rectangles.
    if (height > 384 && width <= 342) return {2, 4};
    const u32 columns = width > 512 ? 4 : width > 256 ? 3 : 2;
    const u32 rows = height > 192 && height <= 384 && width <= 512 ? 3 : 2;
    return {columns, rows};
}

struct Zone { u32 index, depth, buffer; };
// The first eleven records have expandable windows in all four games. The
// last three are eligible only in the sequels.
inline constexpr Zone Zones[] = {
    {0,2,0x1B008},{1,3,0x15004},{2,2,0x15004},{4,2,0x15004},{7,3,0x15004},
    {10,2,0x15004},{12,2,0x15004},{14,3,0x15004},{16,2,0x1B008},{19,2,0x1B008},
    {20,3,0x15004},{3,2,0x15004},{22,3,0xD534},{27,2,0x1B008}
};
struct MapFormat
{
    u32 AppInit, BaseHeap, ArenaGetterOpcode, StartupCRC, TableCRC, Count;
    // Where the stock rows are known, validate the entire list before writing.
    // Otherwise Count covers the full retail table and each row supplies its budget.
    const Zone* ExpectedZones = nullptr;
    u32 ExpectedZoneHeap = 0;
};
inline constexpr MapFormat Originals{0x0200545C, 0x199500, 0xE800F000, 0x33E75CCE, 0x16326AE1, 11, Zones, 0x130400};
inline constexpr MapFormat Sequels{0x020054B8, 0x1A3E00, 0xF800F000, 0xEA074629, 0x86E75344, sizeof(Zones)/sizeof(Zone), Zones, 0x136800};

inline constexpr MapFormat RegionalOriginals{Originals.AppInit, Originals.BaseHeap, Originals.ArenaGetterOpcode, Originals.StartupCRC, Originals.TableCRC, 21};
inline constexpr MapFormat RegionalSequels{Sequels.AppInit, Sequels.BaseHeap, Sequels.ArenaGetterOpcode, Sequels.StartupCRC, Sequels.TableCRC, 29};
inline constexpr MapFormat JapaneseOriginals{Originals.AppInit, 0x199000, Originals.ArenaGetterOpcode, 0x29E7FC95, 0xCEA04A0B, 21};
inline constexpr MapFormat JapaneseSequels{Sequels.AppInit, 0x1A3800, Sequels.ArenaGetterOpcode, 0xF69A5A76, Sequels.TableCRC, 29};

struct Layout
{
    const MapFormat& Format;
    u32 SetupZone, SizeHeap, HeapSetup, Table;
    u32 ArenaHiCall = 0; // Exact displacement where verified against a cartridge.

    const std::array<u32, 2> ThumbEntries{Format.AppInit, SizeHeap};

    // The startup routine calls OS_GetArenaHi and loads HEAP_SETUP_NTR.
    template<class Read>
    bool MatchesAppInit(Read read) const
    {
        // Both arena getters take arena 0. Their branch displacements change
        // with the SDK location. BW calls ARM routines (BLX), B2W2 Thumb (BL).
        const u32 pc = Format.AppInit;
        const u32 hi = read(pc+12);
        // LDR r0, [pc, #imm]; MOVS r1, #2. The retail builds place the
        // heap pointer in different literal slots for this same load.
        const u32 heapLoad = read(pc+0x50);
        const u32 literal = ((pc+0x54) & ~3u) + (heapLoad & 0xFF)*4;
        constexpr u32 opcodeMask = 0xF800F800;
        return read(pc+8) == 0x2000D11C && (!ArenaHiCall || hi == ArenaHiCall) &&
               (hi & opcodeMask) == Format.ArenaGetterOpcode &&
               read(pc+16) == 0x20001C04 && (read(pc+20) & opcodeMask) == Format.ArenaGetterOpcode &&
               read(pc+24) == 0x20001C01 && (heapLoad & 0xFFFFFF00) == 0x21024800 &&
               read(literal) == HeapSetup;
    }

    // Check the BL to GetZoneMapType2 and the MAP_CONFIGS literals in both
    // functions: other field overlays can occupy the same RAM.
    template<class Read>
    bool MatchesFieldOverlay(Read read) const
    {
        return read(SetupZone+8) == 0xFFF6F7FF && read(SetupZone+0x70) == Table &&
               read(SizeHeap+0x10) == Table+0x44;
    }
};
inline constexpr Layout Black{Originals, 0x02189B30, 0x02189BBC, 0x0209D8B0, 0x021D3700, 0xE880F081};
inline constexpr Layout White{Originals, 0x02189B50, 0x02189BDC, 0x0209D8C8, 0x021D3718, 0xE88CF081};
inline constexpr Layout Black2{Sequels, 0x0218143C, 0x021814C8, 0x0208EE68, 0x021CA01C, 0xFEE8F075};
inline constexpr Layout White2{Sequels, 0x0218147C, 0x02181508, 0x0208EE94, 0x021CA050, 0xFEFEF075};

inline constexpr Layout BlackFR{Originals, 0x02189AB0, 0x02189B3C, 0x0209D830, 0x021D3678};
inline constexpr Layout BlackES{Originals, 0x02189AF0, 0x02189B7C, 0x0209D880, 0x021D36C4};
inline constexpr Layout WhiteFR{Originals, 0x02189AD0, 0x02189B5C, 0x0209D848, 0x021D3690};
inline constexpr Layout WhiteES{Originals, 0x02189AF0, 0x02189B7C, 0x0209D898, 0x021D36BC};
inline constexpr Layout Black2FR{Sequels, 0x0218147C, 0x02181508, 0x0208EE78, 0x021CA058};
inline constexpr Layout Black2ES{Sequels, 0x021813FC, 0x02181488, 0x0208EE38, 0x021C9FE0};
inline constexpr Layout White2FR{Sequels, 0x0218149C, 0x02181528, 0x0208EEA4, 0x021CA06C};
inline constexpr Layout White2ES{Sequels, 0x0218141C, 0x021814A8, 0x0208EE64, 0x021C9FF4};

inline constexpr Layout BlackDE{RegionalOriginals, 0x02189A70, 0x02189AFC, 0x0209D830, 0x021D3638};
inline constexpr Layout BlackIT{RegionalOriginals, 0x02189A30, 0x02189ABC, 0x0209D830, 0x021D35E8};
inline constexpr Layout BlackJP{JapaneseOriginals, 0x02189C30, 0x02189CBC, 0x0209D7BC, 0x021D3530};
inline constexpr Layout BlackKO{RegionalOriginals, 0x0218A230, 0x0218A2BC, 0x0209DF4C, 0x021D3DEC};
inline constexpr Layout WhiteDE{RegionalOriginals, 0x02189A90, 0x02189B1C, 0x0209D848, 0x021D3650};
inline constexpr Layout WhiteIT{RegionalOriginals, 0x02189A50, 0x02189ADC, 0x0209D848, 0x021D3600};
inline constexpr Layout WhiteJP{JapaneseOriginals, 0x02189C50, 0x02189CDC, 0x0209D7D4, 0x021D3548};
inline constexpr Layout WhiteKO{RegionalOriginals, 0x0218A230, 0x0218A2BC, 0x0209DF64, 0x021D3DE4};
inline constexpr Layout Black2DE{RegionalSequels, 0x0218137C, 0x02181408, 0x0208EDE8, 0x021C9F88};
inline constexpr Layout Black2IT{RegionalSequels, 0x0218133C, 0x021813C8, 0x0208EDE8, 0x021C9F38};
inline constexpr Layout Black2JP{JapaneseSequels, 0x02180DBC, 0x02180E48, 0x0208EB48, 0x021C9768};
inline constexpr Layout Black2KO{RegionalSequels, 0x02181B7C, 0x02181C08, 0x0208F554, 0x021CA830};
inline constexpr Layout White2DE{RegionalSequels, 0x0218139C, 0x02181428, 0x0208EE14, 0x021C9F9C};
inline constexpr Layout White2IT{RegionalSequels, 0x0218137C, 0x02181408, 0x0208EE14, 0x021C9F6C};
inline constexpr Layout White2JP{JapaneseSequels, 0x02180DDC, 0x02180E68, 0x0208EB74, 0x021C977C};
inline constexpr Layout White2KO{RegionalSequels, 0x02181B9C, 0x02181C28, 0x0208F580, 0x021CA844};

// 72-byte FieldG3DMapperConfig records. The guest allocates its zone heap
// from the same table it later uses for streaming. Update the two fields
// together before sizing. Setup can run with an existing, smaller allocation.
template<class Read, class Write>
bool WidenTable(const Layout& layout, Grid request, Read read, Write write)
{
    const u32 table = layout.Table;
    // The first retail window is 2x2. A patched table in a restored state
    // describes the allocation made on that timeline, including legacy 3x2.
    if (read(layout.HeapSetup+8) != layout.Format.BaseHeap + ExtraHeap || read(table) != 0x200000 ||
        read(table+4) != 0x400000 || read(table+8) != 0x20002) return false;
    struct Change { u32 entry, dimensions, heap; };
    // The largest supported MAP_CONFIGS table (B2W2) contains 29 rows.
    Change changes[29];
    unsigned pending = 0;
    const auto* expected = layout.Format.ExpectedZones;
    const u32 count = layout.Format.Count;
    if (count > 29) return false;
    for (u32 i = 0; i < count; ++i)
    {
        const u32 entry = table + 72*(expected ? expected[i].index : i);
        const u32 dimensions = read(entry+8), buffer = read(entry+52), heap = read(entry+68);
        const u32 depth = dimensions >> 16;
        if (expected && (dimensions != (expected[i].depth<<16 | 2) ||
            buffer != expected[i].buffer || heap != layout.Format.ExpectedZoneHeap)) return false;

        // FullDex widens only two-column streaming windows with bounded sizes.
        if ((dimensions & 0xFFFF) != 2 || depth == 0 || depth > 3 ||
            !buffer || buffer > 0x20000 || !heap || heap > 0x200000) continue;
        // Locator 1 streams the rectangular neighbourhood around the player.
        // Other locators retain their previously supported horizontal extent.
        const bool aroundPlayer = read(entry+12) == 1;
        const u32 rows = aroundPlayer && depth > 1 ? std::max(depth, request.Rows) : depth;
        constexpr u32 MaxStreamingChunks = 9; // 4x2, 3x3 or 2x4; preserve retail depth
        const u32 columns = std::min(request.Columns, aroundPlayer ? MaxStreamingChunks/rows : LegacyGrid.Columns);
        const u32 extra = (columns*rows - 2*depth)*(buffer+0x3000);
        if (extra && extra <= ExtraHeap)
            changes[pending++] = {entry, (rows<<16) | columns, heap+extra};
    }
    for (unsigned i = 0; i < pending; ++i)
    {
        const auto& change = changes[i];
        write(change.entry+8, change.dimensions);
        write(change.entry+68, change.heap);
    }
    return pending != 0;
}
}
