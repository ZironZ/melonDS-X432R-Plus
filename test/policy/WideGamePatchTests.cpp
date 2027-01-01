// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "WideGamePatches.h"
#include "NDS_Header.h"
#include "CRC32.h"
#include "widescreen/Registry.h"
#include "WideMelon.h"
#include "WideScenery.h"
#include "frontend/ScreenLayout.h"
#include <cmath>
#include <map>

using namespace melonDS;

POLICY_TEST(SlantedSkyFillsItsWedgeWithoutFoldingNeighboringHaze)
{
    for (bool right : {false,true})
    {
        Vertex vertices[8]{};
        Polygon sky{}, haze{};
        Polygon* panels[]{&sky,&haze};
        sky.NumVertices=haze.NumVertices=4;
        haze.Translucent=true;
        const int xs[]{0,1800,1800,260,0,180,259,0};
        for (int i=0; i<8; ++i)
        {
            auto& v=vertices[i];
            v.HiresPosition[0]=right ? 4096-xs[i] : xs[i];
            v.HiresPosition[1]=(i%4>=2) ? 500 : 0;
            v.Position[3]=panels[i/4]->FinalW[i%4]=256;
            panels[i/4]->Vertices[i%4]=&v;
        }
        // The two panels meet only at a clipped corner.
        WideScenery separate;
        separate.Build(panels,2,342);
        CHECK_EQ(separate.list.size(),3u);
        // Coincident interior coordinates count even in independently submitted quads.
        vertices[6].HiresPosition[0]=vertices[3].HiresPosition[0];
        WideScenery joined;
        joined.Build(panels,2,342);
        CHECK_EQ(joined.list.size(),2u);
    }
}

POLICY_TEST(SlantedSceneryContinuesAcrossNativeBoundary)
{
    for (int width : {320, 342, 512})
    for (bool right : {false, true})
    for (bool wBuffer : {false, true})
    {
        constexpr int full = 256 * 16;
        const int margin = full * (width - 256) / (2 * width);
        const auto x = [right](int distance) { return right ? full - distance : distance; };
        Vertex vertices[4]{};
        Polygon panel{};
        panel.NumVertices = 4;
        panel.WBuffer = wBuffer;
        Polygon* panels[]{&panel};
        for (unsigned i=0; i<4; ++i)
        {
            auto& v = vertices[i];
            v.HiresPosition[0] = x(i==0 ? margin-64 : 2000);
            v.HiresPosition[1] = i<2 ? 320 : 1280;
            v.Position[3] = panel.FinalW[i] = i<2 ? 240 : 288;
            v.TexCoords[0] = i<2 ? -110 : 110;
            v.FinalColor[0] = i<2 ? 0 : 220;
            panel.FinalZ[i] = i<2 ? 1000 : 1220;
            panel.Vertices[i] = &v;
        }

        WideScenery scenery;
        for (int offset : {-1, 0, 1, 64, 0, -1})
        {
            vertices[3].HiresPosition[0] = x(margin + offset);
            scenery.Build(panels, 1, width);
            CHECK_EQ(scenery.list.size(), 2u);
            CHECK_EQ(vertices[3].HiresPosition[0], x(margin + offset));
            CHECK_EQ(vertices[3].TexCoords[0], 110);
            if (scenery.list.size()!=2) continue;
            CHECK(scenery.list.front() == &panel);
            const auto& strip = *scenery.list.back();
            CHECK_EQ(strip.NumVertices, offset>0 ? 5u : 4u);
            int cuts = 0;
            bool midpoint = false;
            for (unsigned i=0; i<strip.NumVertices; ++i)
            {
                const auto& v = *strip.Vertices[i];
                const int distance = x(v.HiresPosition[0]);
                CHECK(distance >= 0 && distance * width <= full * (width - 256) / 2);
                if (distance != margin) continue;
                ++cuts;
                if (offset == 64 && v.HiresPosition[1] == 800)
                {
                    midpoint = true;
                    // Halfway in screen space is 5/11 along this edge in 3D.
                    CHECK_EQ(v.TexCoords[0], -10);
                    CHECK_EQ(v.FinalColor[0], 100);
                    CHECK_EQ(strip.FinalW[i], 262);
                    CHECK_EQ(strip.FinalZ[i], wBuffer ? 1100 : 1110);
                }
            }
            CHECK_EQ(cuts, offset>0 ? 2 : offset==0 ? 1 : 0);
            if (offset == 64) CHECK(midpoint);
        }

        // An end well inside the picture must still fail the layer test.
        vertices[3].HiresPosition[0] = x(margin + 400);
        WideScenery interior;
        interior.Build(panels, 1, width);
        CHECK_EQ(interior.list.size(), 1u);
    }
}

POLICY_TEST(CommunityCatalogPreservesPublishedProgramsAndRatioCapabilities)
{
    CHECK_EQ(std::size(WideGamePatches::CommunityProfiles),542u);
    CHECK_EQ(sizeof(WideGamePatches::CommunityWords),29536u);
    unsigned custom = 0;
    for (const auto& profile : WideGamePatches::CommunityProfiles)
    {
        CHECK(WideGamePatches::FindCommunity(profile.ID,profile.HeaderCRC)==&profile);
        const auto original=WideGamePatches::BuildCommunityCode(profile,16,10);
        CHECK(WideGamePatches::ValidProgram(original));
        CHECK_EQ(original.size(),profile.Words);
        for (size_t i=0;i<original.size();++i) CHECK_EQ(original[i],WideGamePatches::CommunityWords[profile.Offset+i]);
        if (profile.CustomAspect)
        {
            ++custom;
            for (const auto ratio : {std::array<int,2>{16,9},{21,9},{32,9},{7,4},{4,3}})
            {
                const auto code=WideGamePatches::BuildCommunityCode(profile,ratio[0],ratio[1]);
                CHECK_EQ(code.size(),original.size());
                for(size_t i=0;i<code.size();++i)
                    CHECK_EQ(code[i],i%6==3?WideGamePatches::AspectQ12(ratio[0],ratio[1]):original[i]);
            }
        }
        else
        {
            CHECK(WideGamePatches::BuildCommunityCode(profile,16,9).empty());
            CHECK(WideGamePatches::BuildCommunityCode(profile,32,9).empty());
        }
    }
    CHECK_EQ(custom,334u);
}

POLICY_TEST(CommunityMatchingUsesExactRevisionBeforePublishedWildcard)
{
    const auto* mk=WideGamePatches::FindCommunity("AMCE",0xDEF2);
    CHECK(mk && mk->CustomAspect);
    CHECK(!WideGamePatches::FindCommunity("AMCE",0x6600)); // Empty package is not a usable profile.
    CHECK(!WideGamePatches::FindCommunity("ZZZZ",0xFFFF));
    const auto* wildcard=WideGamePatches::FindCommunity("YV5E",0x1234);
    CHECK(wildcard && wildcard->HeaderCRC==0xFFFF);
    CHECK(!WideGamePatches::FindCommunity("AMCE",0x1234));
}

POLICY_TEST(CommunityRatioAndPayloadValidationRejectUnsupportedInputs)
{
    CHECK_EQ(WideGamePatches::AspectQ12(16,9),0x1C72u);
    CHECK_EQ(WideGamePatches::AspectQ12(21,9),0x2555u);
    CHECK_EQ(WideGamePatches::AspectQ12(32,9),0x38E4u);
    for (const auto bad : {std::array<int,2>{0,9},{16,0},{33,9},{3,4},{32,1},{-1,3}})
        CHECK_EQ(WideGamePatches::AspectQ12(bad[0],bad[1]),0u);
    CHECK(!WideGamePatches::ValidProgram({}));
    CHECK(!WideGamePatches::ValidProgram({0xD2000000}));
    CHECK(!WideGamePatches::ValidProgram({0xE2000000,8}));
    CHECK(!WideGamePatches::ValidProgram({0xE2000000,0xFFFFFFFF}));
    CHECK(!WideGamePatches::ValidProgram({0xC4000000,0}));
    CHECK(!WideGamePatches::ValidProgram({0xCF000000,0}));
    CHECK(!WideGamePatches::ValidProgram({0xDD000000,0}));
    CHECK(!WideGamePatches::ValidProgram({0xD4000009,0}));
    CHECK(WideGamePatches::ValidProgram({0xE2000000,1,0x1234,0}));
}

POLICY_TEST(GamePatchMethodNeverExpandsRendererProjection)
{
    const auto saved=WideMelon::CurrentConfiguration();
    const auto patch=WideMelon::ResolveConfiguration(682,WideMelon::Both,288,true,true,
        true,16,9,150,WideMelon::GamePatch,21,9,true);
    WideMelon::ApplyConfiguration(patch);
    CHECK(!WideMelon::Enabled()); CHECK(WideMelon::NeedsPresentation());
    CHECK_EQ(WideMelon::Width(),256); CHECK_EQ(WideMelon::Height(),192);
    CHECK_EQ(WideMelon::CaptureOverlap(),0); CHECK_EQ(WideMelon::VerticalCaptureOverlap(),0);
    CHECK_EQ(WideMelon::ProjectX(123456),123456); CHECK_EQ(WideMelon::ProjectY(123456),123456);
    CHECK_EQ(WideMelon::DisplayWidth(1),256); // Touch uses the entire stretched logical display.
    const auto renderer=WideMelon::ResolveConfiguration(342,WideMelon::Top,192,true,false,true,16,9,150);
    CHECK_EQ(renderer.Width,512); CHECK_EQ(renderer.Height,288);
    CHECK(renderer!=patch);
    const auto off=WideMelon::ResolveConfiguration(682,WideMelon::Both,288,true,true,false,4,3,100,WideMelon::Off);
    CHECK(!off.NeedsPresentation()); CHECK_EQ(off.Width,256); CHECK_EQ(off.Height,192);
    WideMelon::ApplyConfiguration(saved);
}

POLICY_TEST(StretchedGamePatchTouchMapsWholeNativePictureAfterRotation)
{
    for (int rotation=0;rotation<4;++rotation) for (int kind=0;kind<4;++kind)
    for (float stretch : {1.2f,4.f/3.f,8.f/3.f})
    {
        ScreenLayout layout;
        layout.Setup(2400,1800,ScreenLayoutType(kind),ScreenRotation(rotation),screenSizing_Even,8,false,false,1.f,stretch,true);
        float matrices[kMaxScreenTransforms*6]; int screens[kMaxScreenTransforms];
        const int count=layout.GetScreenTransforms(matrices,screens);
        for(int i=0;i<count;++i) if(screens[i]==1)
        {
            const auto* m=matrices+i*6;
            for(int x : {1,16,128,240,254}) for(int y : {1,96,190})
            {
                int hx=int(std::lround((x+0.5f)*m[0]+(y+0.5f)*m[2]+m[4]));
                int hy=int(std::lround((x+0.5f)*m[1]+(y+0.5f)*m[3]+m[5]));
                CHECK(layout.GetTouchCoords(hx,hy,false));
                CHECK(std::abs(hx-x)<=1); CHECK(std::abs(hy-y)<=1);
            }
        }
    }
}

POLICY_TEST(MarioKartTypedComponentPreservesUserWordsAndAvoidsRepeatedInvalidation)
{
    std::map<u32,u32> memory;
    for (const auto& p:WideGamePatches::MarioKartCull) memory[p.Address]=p.Original;
    unsigned writes=0;
    auto read=[&](u32 a){return memory[a];};
    auto write=[&](u32 a,u32 v){memory[a]=v;++writes;};
    const auto& profile = *WideGamePatches::FindVisibilityCandidate("AMCE", 0);
    auto apply = [&](bool enabled) { return WideGamePatches::ApplyFrame(profile, enabled, 342, 192, 0, read, write).Sites; };
    CHECK_EQ(apply(false),0u);
    memory[WideGamePatches::MarioKartCull[0].Address]=0x12345678;
    CHECK_EQ(apply(true),0x7Eu);
    CHECK_EQ(writes,6u);
    CHECK_EQ(memory[WideGamePatches::MarioKartCull[0].Address],0x12345678u);
    CHECK_EQ(apply(true),0u); CHECK_EQ(writes,6u);
    const auto& overlay=WideGamePatches::MarioKartCull[2]; memory[overlay.Address]=overlay.Original;
    CHECK_EQ(apply(true),4u); CHECK_EQ(writes,7u);
}

POLICY_TEST(MarioKartRacerFrustumSiteHonorsConflictsAndCodeReloads)
{
    const auto& profile = *WideGamePatches::FindVisibilityCandidate("AMCE",0);
    const auto& words = std::get<WideGamePatches::WordPatchSet>(profile.Fix);
    CHECK_EQ(words.Count,7u);
    const auto& racer=words.Patches[6];
    std::map<u32,u32> memory;
    for(unsigned i=0;i<words.Count;++i) memory[words.Patches[i].Address]=words.Patches[i].Replacement;
    unsigned writes=0;
    auto read=[&](u32 a) { return memory[a]; };
    auto write=[&](u32 a,u32 v) { memory[a]=v; ++writes; };
    memory[racer.Address]=0xE1A00000; // Preserve another cheat at this site.
    CHECK_EQ(WideGamePatches::ApplyFrame(profile,true,342,192,0x02000000,read,write).Sites,0u);
    CHECK_EQ(writes,0u);
    memory[racer.Address]=racer.Original; // Original code restored by a state/reload.
    CHECK_EQ(WideGamePatches::ApplyFrame(profile,true,342,192,0x02000000,read,write).Sites,0x40u);
    CHECK_EQ(writes,1u); CHECK_EQ(memory[racer.Address],racer.Replacement);
    CHECK_EQ(WideGamePatches::ApplyFrame(profile,true,342,192,0x02000000,read,write).Sites,0u);
    CHECK_EQ(writes,1u);
}

POLICY_TEST(B2W2RendererFixesMatchRetailCodesIndependentlyOfWiderMaps)
{
    for (const char region : std::string_view("OFSJDIK"))
    {
        for (const char edition : {'E', 'D'})
        {
            const char code[4] = {'I', 'R', edition, region};
            CHECK(WideGamePatches::SupportsB2W2RendererFixes(code));
            // Renderer matching also covers revisions without a memory layout.
            CHECK(!WideGamePatches::FindVisibilityCandidate(code, 2));
        }
    }
    for (const auto code : {"IRBO", "IRAO", "IPGE", "IREX", "IRDX", "BKIE"})
        CHECK(!WideGamePatches::SupportsB2W2RendererFixes(code));
}

POLICY_TEST(VisibilityProfilesRejectOtherBuildsAndNativeViews)
{
    unsigned profileCount = 0;
    for (const auto& group : WideGamePatches::ProfileGroups) profileCount += group.Count;
    CHECK_EQ(profileCount,48u);
    CHECK(WideGamePatches::FindVisibilityCandidate("IREO",0)->Layout<PokemonWideMap::Layout>() == &PokemonWideMap::Black2);
    const auto* white = WideGamePatches::FindVisibilityCandidate("IRDO",0);
    CHECK(white && white->Layout<PokemonWideMap::Layout>() == &PokemonWideMap::White2 && white->KnownROMSize == 0x20000000);
    CHECK(!WideGamePatches::FindVisibilityCandidate("IRDO",1));
    CHECK(!WideGamePatches::FindVisibilityCandidate("IRDX",0));
    for (const auto* game : {"IRBO", "IRAO"})
    {
        const auto* profile = WideGamePatches::FindVisibilityCandidate(game,0);
        CHECK(profile && profile->Layout<PokemonWideMap::Layout>() == (game[2]=='B' ? &PokemonWideMap::Black : &PokemonWideMap::White));
        CHECK(!WideGamePatches::FindVisibilityCandidate(game,1));
    }
    for (const auto& group : WideGamePatches::ProfileGroups)
    for (const auto& p : group)
    {
        CHECK(p.MatchesSHA1(WideGamePatches::KoreanBlack2AlternateHashes[0]) ==
              (std::string_view(p.GameCode) == "IREK"));
        CHECK(WideGamePatches::FindVisibilityCandidate(p.GameCode,p.Revision)==&p);
        CHECK(!WideGamePatches::FindVisibilityCandidate(p.GameCode,2));
        CHECK(!p.MatchesSHA1({}));
        if (p.KnownROMSize)
        {
            CHECK(p.MatchesSHA1(p.DecryptedSHA1));
            CHECK(p.DecryptedSHA1 != p.EncryptedSHA1);
            CHECK(p.MatchesSHA1(p.EncryptedSHA1));
            for (const auto& otherGroup : WideGamePatches::ProfileGroups)
            for (const auto& other : otherGroup)
            {
                if (&other == &p) continue;
                CHECK(!other.MatchesSHA1(p.DecryptedSHA1));
                CHECK(!other.MatchesSHA1(p.EncryptedSHA1));
            }
        }
    }
    CHECK(!WideGamePatches::SupportsVisibilityView(256,192));
    for (const auto view : {std::array<int,2>{308,192},{342,192},{448,192},{682,192},
                           {336,192},{512,288},{384,288},{256,342},{768,768}})
        CHECK(WideGamePatches::SupportsVisibilityView(view[0],view[1]));
}

// Synthetic ARM9 with two distinct routines. No cartridge data is required.
POLICY_TEST(WidescreenMatcherAcceptsIndependentEditsAndRequiresEveryPatchContext)
{
    using namespace WideGamePatches;
    NDSHeader header{};
    header.ARM9ROMOffset = 0x4000;
    header.ARM9RAMAddress = 0x02000000;
    header.ARM9EntryAddress = header.ARM9RAMAddress + 0x800;
    header.ARM9Size = 0x1000;
    std::vector<u8> rom(0x5400, 0);
    const auto put = [&](u32 offset, u32 word) { std::memcpy(rom.data()+offset, &word, 4); };
    put(0x4840, 0xDEC00621);
    put(0x4844, 0x2106C0DE);
    put(0x4A00, 0x12345678);
    put(0x4B00, 0xDEADBEEF);
    const WordPatch sites[] = {
        {0x02000A00, 0x12345678, 0, CRC32(rom.data()+0x49F0, 64)},
        {0x02000B00, 0xDEADBEEF, 0, CRC32(rom.data()+0x4AF0, 64)}
    };
    const VisibilityProfile profile{"fixture","TEST",0,0,{},{},WordPatchSet{sites}};
    const auto matches = [&] { return profile.MatchesROM(header, rom.data(), u32(rom.size())); };
    CHECK(matches());
    rom[0x5200] ^= 1; // unrelated file
    rom[0x4C00] ^= 1; // unrelated ARM9 function
    CHECK(matches());
    for (const auto offset : {0x4A00, 0x4AFF, 0x4B00})
    {
        rom[offset] ^= 1;
        CHECK(!matches());
        rom[offset] ^= 1;
    }

    // A compact BLZ suffix expands three literals and a distance-three run.
    // The checked routines in the uncompressed prefix retain their addresses.
    put(0x4838, header.ARM9RAMAddress + header.ARM9Size);
    const u8 stream[] = {0, 0xF0, 1, 2, 3, 0x10};
    std::memcpy(rom.data()+0x4FF2, stream, sizeof(stream));
    put(0x4FF8, 0x0800000E);
    put(0x4FFC, 7);
    CHECK(matches());
    rom[0x4FF2] = 255; // reference beyond the expanded output
    CHECK(!matches());
    rom[0x4FF2] = 0;
    put(0x4FFC, 0xFFFFFFFF);
    CHECK(!matches());
    header.ARM9ROMOffset = 0xFFFFFFF0;
    CHECK(!matches());
}

POLICY_TEST(VisibilityReturnStubsAreGuardedAsOneUnitAndReapplyAfterReload)
{
    for (const auto& group : WideGamePatches::ProfileGroups)
    for (const auto& profile : group)
    {
        const auto* patchSet = std::get_if<WideGamePatches::WordPatchSet>(&profile.Fix);
        if (!patchSet || !patchSet->PredicateEntry) continue;
        const auto& words = *patchSet;
        std::map<u32,u32> memory;
        unsigned writes=0;
        auto read=[&](u32 a) { return memory[a]; };
        auto write=[&](u32 a,u32 v) { memory[a]=v; ++writes; };
        auto restore=[&] { for(unsigned i=0;i<words.Count;++i) memory[words.Patches[i].Address]=words.Patches[i].Original; };
        restore();
        // Defer while the CPU might already have executed/prefetched the push.
        for (u32 offset : {0u,4u,8u,12u})
            CHECK_EQ(WideGamePatches::ApplyFrame(profile,true,342,192,words.Patches[0].Address+offset,read,write).Sites,0u);
        CHECK_EQ(writes,0u);
        CHECK_EQ(WideGamePatches::ApplyFrame(profile,true,342,192,0x02000000,read,write).Sites,3u);
        CHECK_EQ(writes,2u);
        CHECK_EQ(WideGamePatches::ApplyFrame(profile,true,342,192,0x02000000,read,write).Sites,0u);
        CHECK_EQ(writes,2u);
        restore();
        CHECK_EQ(WideGamePatches::ApplyFrame(profile,true,342,192,0x02000000,read,write).Sites,3u);
        CHECK_EQ(writes,4u);
        // A different cheat, overlay, or partially patched state must never
        // leave a pushed stack paired with our early return.
        for(unsigned conflict=0;conflict<words.Count;++conflict)
        {
            restore(); memory[words.Patches[conflict].Address]=0xE1A00000;
            CHECK_EQ(WideGamePatches::ApplyFrame(profile,true,342,192,0x02000000,read,write).Sites,0u);
            CHECK_EQ(writes,4u);
            restore(); memory[words.Patches[conflict].Address]=words.Patches[conflict].Replacement;
            CHECK_EQ(WideGamePatches::ApplyFrame(profile,true,342,192,0x02000000,read,write).Sites,0u);
            CHECK_EQ(writes,4u);
        }
    }
}

POLICY_TEST(SpiritTracksOnlyChangesTheInitializedVisibilityTable)
{
    using namespace WideGamePatches;
    struct Fixture { const char* code; u8 revision; u32 fn, guards, table, last; };
    const Fixture fixtures[] = {
        {"BKIE",0,0x020764A0,0x020B5350,0x020B2430,0x0203E93C},
        {"BKIP",0,0x020764C0,0x020B5370,0x020B2450,0x0203E964},
        {"BKIE",1,0x020764D4,0x020B5398,0x020B2470,0x0203E93C},
        {"BKIJ",0,0x02077B78,0x020B6B78,0x020B3C50,0x0203FEB0},
        {"BKIP",1,0x020764F4,0x020B53B8,0x020B2490,0x0203E964}};
    for (const auto& fixture : fixtures)
    {
        const u32 fn=fixture.fn, guards=fixture.guards, table=fixture.table;
        const auto* profile = FindVisibilityCandidate(fixture.code,fixture.revision);
        CHECK(profile && profile->Layout<SpiritTracksCamera>());
        if (!profile || !profile->Layout<SpiritTracksCamera>()) continue;
        for (const auto& hash : SpiritTracksEUR1AlternateHashes)
            CHECK_EQ(profile->MatchesSHA1(hash), fixture.revision == 1 && std::string_view(fixture.code) == "BKIP");
        std::map<u32,u32> ram{{fn-12,guards},{fn-8,table},{fn+0x1C8,guards},
            {fn+0x1CC,table},{fn+0x1D0,fixture.last},{guards+8,1},{guards+12,1},{table,2304},{table+4,3072}};
        auto apply=[&](int width,u32 pc=0){
            return ApplyFrame(*profile,width != 256,width,192,pc,[&](u32 a){return ram.at(a);},
                [&](u32 a,u32 v){CHECK(a==table || a==table+4);ram.at(a)=v;}).Sites;
        };
        CHECK(!apply(342,fn-0x1DC)); CHECK(!apply(342,fn+0x1D8));
        ram[guards+12]=0; CHECK(!apply(342)); ram[guards+12]=1;
        CHECK(apply(342)); CHECK_EQ(ram[table+4],2300u); CHECK_EQ(ram[table],1292u);
        CHECK(!apply(342)); CHECK(apply(448)); CHECK(apply(256));
        CHECK_EQ(ram[table+4],3072u); CHECK_EQ(ram[table],2304u);
        ram[table]=0; CHECK(!apply(342)); ram[table]=2304;
        for (const u32 address : {fn-12,fn-8,fn+0x1C8,fn+0x1CC,fn+0x1D0})
        {
            const u32 original=ram[address];
            ram[address]=0; CHECK(!apply(342)); ram[address]=original;
        }
    }
}

POLICY_TEST(PhantomPlanesPreserveTheSphereTestAndMigrateOldStates)
{
    using namespace WideGamePatches;
    std::map<u32,u32> mem{{0x02087070,0xE92D4FF0},{0x0208707C,0xE5991008},
        {0x02087080,0xE3A00A01},{0x02087084,0xEBFDCA15},{0x020870C4,0xE3A00A01},
        {0x020870C8,0xEBFDCA04}};
    for (auto p:LegacyZeldaCull) mem[p.Address]=p.Replacement;
    auto apply=[&](int w,int h,u32 pc=0){
        return ApplyPhantomPlanes(PhantomUSA,w,h,pc,[&](u32 a){return mem.at(a);},[&](u32 a,u32 v){mem.at(a)=v;});
    };
    const auto before=mem;
    CHECK(!apply(342,192,0x02088018)); CHECK(!apply(342,192,0x02087090)); CHECK(mem==before);
    mem[0x02088018]=0;
    CHECK(!apply(342,192)); CHECK_EQ(mem[0x02087080],0xE3A00A01u);
    mem=before;
    CHECK(apply(342,192)); CHECK(!apply(342,192));
    for (auto p:LegacyZeldaCull) CHECK_EQ(mem[p.Address],p.Original);
    CHECK(ValidCornerMove(mem[0x02087080],3056,3056));
    CHECK(ValidCornerMove(mem[0x020870C4],4096,4096));
    CHECK(apply(384,288)); // Both axes 150%: original aspect, wider vertical planes.
    CHECK(ValidCornerMove(mem[0x02087080],4096,4096));
    CHECK(ValidCornerMove(mem[0x020870C4],2720,2720));
}

POLICY_TEST(EuropeanPhantomUsesItsOwnOverlayForActorsAndScenery)
{
    using namespace WideGamePatches;
    const auto* profile = FindVisibilityCandidate("AZEP",0);
    CHECK(profile && profile->Layout<PhantomCamera>() == &PhantomEUR);
    if (!profile || !profile->Layout<PhantomCamera>()) return;
    CHECK(!FindVisibilityCandidate("AZEP",1));
    std::map<u32,u32> ram{{0x020870D0,0xE92D4FF0},{0x020870DC,0xE5991008},
        {0x020870E0,0xE3A00A01},{0x020870E4,0xEBFDC9FD},{0x02087124,0xE3A00A01},
        {0x02087128,0xEBFDC9EC},{0x02088074,0xE92D41F8},{0x02088078,0xE24DD00C}};
    for (const auto& site : ZeldaCameraSites) ram[site.Address+0x60]=site.Original;
    auto read=[&](u32 a){return ram.at(a);};
    auto write=[&](u32 a,u32 value){ram.at(a)=value;};
    auto actors=[&](u32 pc){return ApplyPhantomPlanes(*profile->Layout<PhantomCamera>(),342,192,pc,read,write);};
    auto scenery=[&](u32 pc){return ApplyZeldaCameraFix(*profile->Layout<PhantomCamera>(),342,192,pc,read,write);};
    const auto original=ram;
    CHECK(!actors(0x02088098)); CHECK(!actors(0x02087250)); CHECK(!scenery(0x0208A820));
    CHECK(ram==original);
    ram[0x020870E4]=PhantomUSA.HorizontalCall;
    CHECK(!actors(0));
    ram=original;
    CHECK(actors(0)); CHECK(scenery(0));
    CHECK_EQ(ram[0x020870E0],PlaneNumerator(4096u*256/342));
    CHECK_EQ(ram[0x02088074],0xE92D41F8u);
    CHECK_EQ(ram[0x0208A4E8],CornerMove(-43));
    CHECK(!actors(0)); CHECK(!scenery(0));
}

POLICY_TEST(ZeldaSceneryWindowSupportsSavedStatesAndRejectsMixedCode)
{
    std::map<u32,u32> memory;
    unsigned writes=0;
    auto read=[&](u32 a) { return memory[a]; };
    auto write=[&](u32 a,u32 v) { memory[a]=v; ++writes; };
    auto restore=[&] { for (const auto& p : WideGamePatches::ZeldaCameraSites) memory[p.Address]=p.Original; };
    auto apply=[&](int w,int h,u32 pc=0x02000000) {
        return WideGamePatches::ApplyZeldaCameraFix(WideGamePatches::PhantomUSA,w,h,pc,read,write);
    };
    restore();
    // State 3 already contains the old sphere bypass. It must not gate the
    // independent camera window fix or be overwritten by it.
    for (const auto& p : WideGamePatches::LegacyZeldaCull) memory[p.Address]=p.Replacement;
    CHECK(!apply(256,192)); CHECK(!apply(770,288)); CHECK(!apply(383,288));
    for (u32 pc : {0x0208A404u,0x0208A488u,0x0208A610u,0x0208A7E4u})
        CHECK(!apply(384,288,pc));
    CHECK_EQ(writes,0u);
    CHECK(apply(384,288));
    // Independently reviewed ARM words from the working 150% replay.
    CHECK_EQ(memory[0x0208A488],0xE3E0003Fu); // x=-64
    CHECK_EQ(memory[0x0208A4AC],0xE3E0102Fu); // y=-48
    CHECK_EQ(memory[0x0208A4F4],0xE3A00D05u); // x=320 (319 rounded outward)
    CHECK_EQ(memory[0x0208A530],0xE3A010EFu); // y=239
    CHECK_EQ(memory[0x0208A4B4],0xE58D2014u); // zero argument, not negative x
    CHECK_EQ(memory[0x02088014],0xE3A00001u);
    const unsigned initial=writes;
    CHECK(!apply(384,288)); CHECK_EQ(writes,initial);
    // Complete patches saved at other view sizes can be replaced safely.
    CHECK(apply(768,768)); CHECK(apply(342,192)); CHECK(apply(384,288));
    const auto saved=memory;
    for (const auto& p : WideGamePatches::ZeldaCameraSites)
    {
        restore(); memory[p.Address]=0xE1A01001;
        const unsigned before=writes;
        CHECK(!apply(384,288)); CHECK_EQ(writes,before);
        memory=saved; memory[p.Address]=0xE1A01001;
        CHECK(!apply(512,288)); CHECK_EQ(writes,before);
    }
    restore(); CHECK(apply(384,288)); // original code reloaded from state
}

static void CheckWiderMapTable(const PokemonWideMap::Layout& layout)
{
    using namespace PokemonWideMap;
    const u32 Table = layout.Table, HeapSizeAddress = layout.HeapSetup+8;
    std::map<u32, u32> ram;
    ram[Table] = 0x200000;
    ram[Table+4] = 0x400000;
    for (int i : {0,1,2,3,4,7,10,12,14,16,19,20,22,27})
    {
        const u32 entry = Table+72*i;
        const bool deep = i==1 || i==7 || i==14 || i==20 || i==22;
        const bool large = i==0 || i==16 || i==19 || i==27;
        ram[entry+8] = deep ? 0x30002 : 0x20002;
        ram[entry+52] = large ? 0x1B008 : i==22 ? 0xD534 : 0x15004;
        ram[entry+68] = 0x136800;
    }
    unsigned writes = 0;
    auto apply = [&] {
        return WidenTable(layout, LegacyGrid, [&](u32 a) { return ram[a]; },
                          [&](u32 a, u32 v) { ram[a]=v; ++writes; });
    };
    ram[HeapSizeAddress] = layout.Format.BaseHeap;
    CHECK(!apply());
    ram[HeapSizeAddress] += ExtraHeap;
    ram[Table+72*27+8] = 0x20003;
    CHECK(!apply());
    CHECK_EQ(writes, 0u);
    ram[Table+72*27+8] = 0x20002;
    CHECK(apply());
    CHECK_EQ(writes, 28u);
    CHECK_EQ(ram[Table+8], 0x20003u);
    CHECK_EQ(ram[Table+68], 0x136800u+2*(0x1B008u+0x3000u));
    CHECK_EQ(ram[Table+72*22+8], 0x30003u);
    CHECK(!apply());
    CHECK_EQ(writes, 28u);
}

POLICY_TEST(UnovaStreamingWindowsBudgetTheSelectedViewportBeforeAllocation)
{
    using namespace PokemonWideMap;
    struct Example { int width, height; u32 columns, rows; };
    constexpr Example cases[] = {
        {256,192,2,2}, {342,192,3,2}, {682,192,4,2}, {512,288,3,3},
        {256,384,2,3}, {256,768,2,4}, {342,576,2,4}, {512,768,3,2}, {768,768,4,2}
    };
    struct Edition { const Layout* layout; const MapFormat& stockFormat; };
    const Edition editions[] = {{&Black, Originals}, {&White, Originals}, {&Black2, Sequels},
                                {&White2, Sequels}, {&BlackJP, Originals}, {&White2KO, Sequels}};
    for (const auto& [layout, stockFormat] : editions)
    {
        const u32 base = stockFormat.ExpectedZoneHeap;
        std::map<u32,u32> stock{{layout->Table, 0x200000}, {layout->Table+4, 0x400000},
                                {layout->HeapSetup+8, layout->Format.BaseHeap+ExtraHeap}};
        for (unsigned i=0; i<stockFormat.Count; ++i)
        {
            const auto zone = Zones[i];
            const auto entry = layout->Table + 72*zone.index;
            stock[entry+8] = zone.depth<<16 | 2;
            stock[entry+12] = zone.index == 0 || zone.index == 7 || zone.index == 19;
            stock[entry+52] = zone.buffer;
            stock[entry+68] = base;
        }
        for (auto e : cases)
        {
            auto ram = stock;
            const auto read = [&](u32 a) { return ram.count(a) ? ram.at(a) : 0u; };
            const auto write = [&](u32 a, u32 v) { ram[a] = v; };
            const Grid grid = GridForView(e.width, e.height);
            const bool changed = WidenTable(*layout, grid, read, write);
            CHECK_EQ(changed, e.columns != 2 || e.rows != 2);
            CHECK_EQ(read(layout->Table+8), (e.rows<<16) | e.columns);
            CHECK_EQ(read(layout->Table+68), base+(e.rows*e.columns-4)*(Zones[0].buffer+0x3000));
            // Row 7 starts three deep. Row 2 uses the whole-matrix locator.
            const auto deep = read(layout->Table+72*7+8);
            CHECK((deep>>16) >= 3 && (deep>>16)*(deep&0xFFFF) <= 9);
            CHECK_EQ(read(layout->Table+72*2+8), 0x20000u+std::min(e.columns,3u));
            if (changed)
            {
                // Restored RAM is authoritative even under a different FOV.
                const auto allocated = ram;
                CHECK(!WidenTable(*layout, GridForView(768,768), read, write));
                CHECK(ram == allocated);
            }
        }
    }
}

POLICY_TEST(PokemonWiderMapsUseOnlyTheSelectedEditionsHooksAndTable)
{
    using namespace PokemonWideMap;
    // English White 2 startup and overlay 36 literal pools and Thumb BLs.
    std::map<u32,u32> memory{{0x020054C0,0x2000D11C},{0x020054C4,0xFEFEF075},
        {0x020054C8,0x20001C04},{0x020054CC,0xFF04F075},{0x020054D0,0x20001C01},{0x02005508,0x2102484B},{0x02005638,0x0208EE94},
        {0x02181484,0xFFF6F7FF},{0x021814EC,0x021CA050},{0x02181518,0x021CA094}};
    auto read = [&](u32 address) { return memory[address]; };
    CHECK(White2.MatchesAppInit(read)); CHECK(White2.MatchesFieldOverlay(read));
    CHECK(!Black2.MatchesAppInit(read)); CHECK(!Black2.MatchesFieldOverlay(read));
    const WideGamePatches::ThumbHooks whiteHooks{White2.ThumbEntries.data(), White2.ThumbEntries.size()};
    const WideGamePatches::ThumbHooks blackHooks{Black2.ThumbEntries.data(), Black2.ThumbEntries.size()};
    CHECK(whiteHooks.Contains(0x02181508u)); CHECK(!blackHooks.Contains(0x02181508u));
    CHECK(!whiteHooks.Contains(White2.SetupZone));
    CHECK(!whiteHooks.Contains(Black2.SetupZone)); CHECK(!whiteHooks.Contains(Black2.SizeHeap));
    memory[0x02181518]=Black2.Table+0x44;
    CHECK(!White2.MatchesFieldOverlay(read));
    CheckWiderMapTable(Black2);
    CheckWiderMapTable(White2);
}

POLICY_TEST(RegionalUnovaMapProfilesMatchFullDexHooks)
{
    using namespace PokemonWideMap;
    struct Fixture { const char* code; u32 setup, size, heap, table; };
    const Fixture editions[] = {
        {"IRBF", 0x02189AB0, 0x02189B3C, 0x0209D830, 0x021D3678},
        {"IRBS", 0x02189AF0, 0x02189B7C, 0x0209D880, 0x021D36C4},
        {"IRAF", 0x02189AD0, 0x02189B5C, 0x0209D848, 0x021D3690},
        {"IRAS", 0x02189AF0, 0x02189B7C, 0x0209D898, 0x021D36BC},
        {"IREF", 0x0218147C, 0x02181508, 0x0208EE78, 0x021CA058},
        {"IRES", 0x021813FC, 0x02181488, 0x0208EE38, 0x021C9FE0},
        {"IRDF", 0x0218149C, 0x02181528, 0x0208EEA4, 0x021CA06C},
        {"IRDS", 0x0218141C, 0x021814A8, 0x0208EE64, 0x021C9FF4},
        {"IRBD", 0x02189A70, 0x02189AFC, 0x0209D830, 0x021D3638},
        {"IRBI", 0x02189A30, 0x02189ABC, 0x0209D830, 0x021D35E8},
        {"IRBJ", 0x02189C30, 0x02189CBC, 0x0209D7BC, 0x021D3530},
        {"IRBK", 0x0218A230, 0x0218A2BC, 0x0209DF4C, 0x021D3DEC},
        {"IRAD", 0x02189A90, 0x02189B1C, 0x0209D848, 0x021D3650},
        {"IRAI", 0x02189A50, 0x02189ADC, 0x0209D848, 0x021D3600},
        {"IRAJ", 0x02189C50, 0x02189CDC, 0x0209D7D4, 0x021D3548},
        {"IRAK", 0x0218A230, 0x0218A2BC, 0x0209DF64, 0x021D3DE4},
        {"IRED", 0x0218137C, 0x02181408, 0x0208EDE8, 0x021C9F88},
        {"IREI", 0x0218133C, 0x021813C8, 0x0208EDE8, 0x021C9F38},
        {"IREJ", 0x02180DBC, 0x02180E48, 0x0208EB48, 0x021C9768},
        {"IREK", 0x02181B7C, 0x02181C08, 0x0208F554, 0x021CA830},
        {"IRDD", 0x0218139C, 0x02181428, 0x0208EE14, 0x021C9F9C},
        {"IRDI", 0x0218137C, 0x02181408, 0x0208EE14, 0x021C9F6C},
        {"IRDJ", 0x02180DDC, 0x02180E68, 0x0208EB74, 0x021C977C},
        {"IRDK", 0x02181B9C, 0x02181C28, 0x0208F580, 0x021CA844}};
    for (const auto& e : editions)
    {
        const bool sequel = e.code[2]=='D' || e.code[2]=='E';
        const u32 length = sequel ? 0x20000000 : 0x10000000;
        const u8 revision = sequel && e.code[3]=='J' ? 1 : 0;
        const auto* profile = WideGamePatches::FindVisibilityCandidate(e.code,revision);
        CHECK(profile && profile->KnownROMSize == length && profile->Layout<PokemonWideMap::Layout>());
        if (!profile || !profile->Layout<PokemonWideMap::Layout>()) continue;
        CHECK(!WideGamePatches::FindVisibilityCandidate(e.code,revision^1));
        const auto& layout = *profile->Layout<PokemonWideMap::Layout>();
        const u32 pc = sequel ? 0x020054B8 : 0x0200545C;
        const u32 call = sequel ? 0xFEFEF075 : 0xE880F081;
        const u32 literalOffset = e.code[3]=='J' ? (sequel ? 0x17C : 0x184) : 0x180;
        const u32 heapLoad = 0x21024800 | ((literalOffset-0x54)/4);
        std::map<u32,u32> ram{{pc+8,0x2000D11C},{pc+12,call},{pc+16,0x20001C04},
            {pc+20,call},{pc+24,0x20001C01},{pc+0x50,heapLoad},{pc+literalOffset,e.heap},{e.setup+8,0xFFF6F7FF},
            {e.setup+0x70,e.table},{e.size+0x10,e.table+0x44}};
        auto read = [&](u32 a) { return ram[a]; };
        const WideGamePatches::ThumbHooks hooks{layout.ThumbEntries.data(), layout.ThumbEntries.size()};
        CHECK(hooks.Contains(pc) && !hooks.Contains(e.setup) && hooks.Contains(e.size));
        CHECK(layout.MatchesAppInit(read) && layout.MatchesFieldOverlay(read));
        ram[pc+0x50] ^= 1; // Valid load, different literal.
        CHECK(!layout.MatchesAppInit(read));
        ram[pc+0x50] = heapLoad ^ 0x100; // Wrong destination register.
        CHECK(!layout.MatchesAppInit(read));
        ram[pc+0x50] = heapLoad;
        ram[pc+12] = 0;
        ram[e.size+0x10] = 0;
        CHECK(!layout.MatchesAppInit(read) && !layout.MatchesFieldOverlay(read));
        if (std::string_view("DIJK").find(e.code[3]) != std::string_view::npos)
        {
            const u32 rows = sequel ? 29 : 21;
            CHECK(!layout.Format.ExpectedZones);
            CHECK_EQ(layout.Format.Count, rows);
            const u32 baseHeap = e.code[3]=='J' ? (sequel ? 0x1A3800 : 0x199000)
                                                 : (sequel ? 0x1A3E00 : 0x199500);
            CHECK_EQ(layout.Format.BaseHeap, baseHeap);
            ram = {{e.table,0x200000},{e.table+4,0x400000},{e.heap+8,baseHeap}};
            // Use different budgets and depths. The row past the table and
            // the single-column row must survive both patching and re-entry.
            for (u32 i : {0u,1u,rows-1,rows})
            {
                const u32 row = e.table + 72*i;
                ram[row+8] = i==1 ? 0x20001 : i==0 ? 0x20002 : 0x30002;
                ram[row+52] = 0x15004 + i;
                ram[row+68] = 0x120000 + i;
            }
            const u32 oversized = e.table+72*2;
            ram[oversized+8]=0x20002;
            ram[oversized+52]=0x20001;
            ram[oversized+68]=0x120000;
            auto write = [&](u32 a,u32 v){ram[a]=v;};
            CHECK(!WidenTable(layout,LegacyGrid,read,write));
            ram[e.heap+8] += ExtraHeap;
            CHECK(WidenTable(layout,LegacyGrid,read,write));
            CHECK(!WidenTable(layout,LegacyGrid,read,write));
            CHECK_EQ(ram[oversized+8],0x20002u);
            CHECK_EQ(ram[oversized+68],0x120000u);
            for (u32 i : {0u,1u,rows-1,rows})
            {
                const u32 row = e.table + 72*i;
                const bool widened = i==0 || i==rows-1;
                CHECK_EQ(ram[row+8]&0xFFFF, widened ? 3u : i==1 ? 1u : 2u);
                CHECK_EQ(ram[row+68], 0x120000+i + (widened ? (i==0 ? 2 : 3)*(0x18004+i) : 0));
            }
        }
        else if (sequel) CheckWiderMapTable(layout);
    }
}

POLICY_TEST(OriginalUnovaMapsWidenElevenRecordsWithinTheTwentyOneEntryOverlay)
{
    using namespace PokemonWideMap;
    for (const auto* game : {&Black, &White, &BlackFR, &BlackES, &WhiteFR, &WhiteES})
    {
        const u32 table = game->Table;
        std::array<u32, 21*18> rows{};
        rows[0] = 0x200000;
        rows[1] = 0x400000;
        for (unsigned i = 0; i < 21; ++i)
        {
            const bool deep = i==1 || i==7 || i==14 || i==20;
            rows[i*18+2] = (deep ? 3u : 2u)<<16 | 2u;
            rows[i*18+13] = (i==0 || i==16 || i==19) ? 0x1B008 : 0x15004;
            rows[i*18+17] = 0x130400;
        }
        const auto original = rows;
        auto read = [&](u32 addr) {
            return addr == game->HeapSetup+8 ? 0x319500u : rows.at((addr-table)/4);
        };
        auto write = [&](u32 addr, u32 value) { rows.at((addr-table)/4) = value; };
        rows[20*18+17] = 0;
        const auto invalid = rows;
        CHECK(!WidenTable(*game, LegacyGrid, read, write));
        CHECK(rows == invalid);
        rows = original;
        CHECK(WidenTable(*game, LegacyGrid, read, write));
        auto expected = original;
        for (int i : {0,1,2,4,7,10,12,14,16,19,20})
        {
            ++expected[i*18+2];
            expected[i*18+17] += (expected[i*18+2]>>16) * (expected[i*18+13]+0x3000);
        }
        CHECK(rows == expected);
        CHECK(!WidenTable(*game, LegacyGrid, read, write));
        CHECK(rows == expected);
    }
}

POLICY_TEST(ZeldaSceneryCornerEncodingNeverShrinksSupportedViews)
{
    auto decode=[](u32 word) {
        u32 value=WideGamePatches::RotateRight(word&255,((word>>8)&15)*2);
        return (word&0x00400000) ? s32(~value) : s32(value);
    };
    for (int extent=192; extent<=768; extent+=2)
    {
        const int margin=(extent-192)/2;
        const int near=decode(WideGamePatches::CornerMove(-margin));
        const int far=decode(WideGamePatches::CornerMove(191+margin));
        CHECK(near <= -margin && near >= -margin-3);
        CHECK(far >= 191+margin && far <= 191+margin+3);
    }
}
