// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "LayerCompositionRules.h"
#include "NativeLayerDebug.h"
using namespace melonDS;

POLICY_TEST(WindowPermissionsPreserveRectanglePrecedenceAndLatchedRegions)
{
    for(u32 bits=0;bits<8;++bits)
    {
        const u32 expected=bits&1?0x12:bits&2?0x34:bits&4?0x56:0x78;
        CHECK(SelectWindowPermissions(0x12345678,bits&1,bits&2,bits&4)==expected);
    }
    for(u32 regions=0;regions<8;++regions)for(u32 left:{0u,1u,128u,255u,256u})
        for(u32 right:{left,256u})for(u32 x=0;x<256;++x)
        {
            const u32 bit=x<left?1:x<right?2:4;
            CHECK(InsideWindowRegion(x,left,right,regions)==((regions&bit)!=0));
        }
}

POLICY_TEST(OBJMosaicLatchMatchesNativeAndOpenGLFlags)
{
    for(u32 phase=0;phase<16;++phase)for(bool current:{false,true})for(bool previous:{false,true})
        for(u32 priority=0;priority<4;++priority)for(u32 oldPriority=0;oldPriority<4;++oldPriority)
            CHECK_EQ(ShouldLatchOBJMosaic(phase,current,previous,priority,oldPriority),
                phase==0||!current||!previous||priority<oldPriority);
    // Transparent pixels still carry mosaic and BG-relative priority.
    CHECK(!ShouldLatchOBJMosaic(3,true,true,2,1));
    CHECK(ShouldLatchOBJMosaic(3,true,true,0,1));
    CHECK(ShouldLatchOBJMosaic(3,true,false,2,1));
}

POLICY_TEST(EquivalentOBJWindowPermissionsNeedNoAlternativeStack)
{
    for(u32 outside=0;outside<256;++outside)for(u32 object=0;object<256;++object)
        CHECK_EQ(OBJWindowChangesPermissions(0x12340000u|(object<<8)|outside),(outside&63u)!=(object&63u));
    CHECK(OBJWindowChangesPermissions(0x00002000u)); // effects alone change metadata
    CHECK(!OBJWindowChangesPermissions(0x0000C000u)); // unused bits do not
}

POLICY_TEST(BackgroundArtworkSlotsAndIntentStayIndependent)
{
    CHECK(BGArtworkSlot(2)==0);CHECK(BGArtworkSlot(3)==1);
    u32 slots=0,masks=0;
    for(u32 layer=0;layer<4;++layer)
    {
        CHECK(!(slots&(1u<<BGArtworkSlot(layer))));slots|=1u<<BGArtworkSlot(layer);
        CHECK(!(masks&BGArtworkMask(layer)));masks|=BGArtworkMask(layer);
    }
    CHECK(slots==15);CHECK(!(masks&1));CHECK(!(masks&48));
}

POLICY_TEST(LayerOrderPreservesPriorityAndNativeTies)
{
    for (u32 p=0;p<4;++p)
        for (u32 layer=0;layer<5;++layer)
        {
            CHECK(LayerAtOrder(LayerOrderKey(layer,p)) == layer);
            CHECK(LayerOrderKey(4,p) < LayerOrderKey(0,p));
            if (layer<3) CHECK(LayerOrderKey(layer,p) < LayerOrderKey(layer+1,p));
            if (p<3) CHECK(LayerOrderKey(layer,p) < LayerOrderKey(4,p+1));
        }
}
POLICY_TEST(LayerEffectsDistinguishSpecialAlphaAndWindowPermission)
{
    CHECK(LayerColorEffect(4,8,0,0,4|0x800|0x40,1,8,9,3,true)==(1|8<<8|9<<16));
    CHECK(LayerColorEffect(4,8,0,0,4|0x800|0x40,1,8,9,3,false)==0);
    CHECK(LayerColorEffect(4,8,0,0,4|0x40,1,8,9,3,true)==0);
    CHECK(LayerColorEffect(1,8,1,31,0x800,0,8,9,3,false)==4);
    CHECK(LayerColorEffect(16,8,2,0,0x800,0,8,9,3,false)==(1|8<<8|9<<16));
    CHECK(LayerColorEffect(16,8,3,5,0x800,0,8,9,3,false)==(1|5<<8|11<<16));
    CHECK(LayerColorEffect(4,8,0,0,4|0x80,2,8,9,3,true)==(2|3<<8));
    CHECK(LayerColorEffect(4,8,0,0,4|0xC0,3,8,9,3,true)==(3|3<<8));
}

POLICY_TEST(ExposedOBJSelectsOneSemanticObjectLayerAgainstTheBackgroundStack)
{
    for(u32 first=0;first<27;++first)for(u32 second=first+1;second<28;++second)
    for(u32 object=0;object<29;++object)
    {
        const u32 keys[]{first,second,object};u32 a=0,b=1;
        // Independent stable enumeration of the two smallest candidate keys.
        for(u32 i=0;i<3;++i){
            u32 rank=0;for(u32 j=0;j<3;++j)rank+=keys[j]<keys[i]||(keys[j]==keys[i]&&j<i);
            if(rank==0)a=i;if(rank==1)b=i;
        }
        CHECK(SelectExposedLayerPair(first,second,object)==(a|(b<<8)));
    }
}
POLICY_TEST(ConstantBackdropProofPreservesBGOrderingTargetsAndEffectGates)
{
    for(u32 priorities=0;priorities<256;++priorities)for(u32 visible=0;visible<16;++visible)for(u32 bg=0;bg<4;++bg){
        bool lower=false;for(u32 other=0;other<4;++other)if(visible&(1u<<other)){
            u32 a=(priorities>>(bg*2))&3,b=(priorities>>(other*2))&3;
            lower|=b>a||(b==a&&other>bg);
        }
        CHECK(HasLowerBackground(visible,priorities,bg)==lower);
    }
    for(u32 mask=0;mask<64;++mask)for(u32 bg=0;bg<4;++bg)
        CHECK(HasEqualBackdropTargetMembership(mask,bg)==(bool(mask&(1u<<bg))==bool(mask&32)));
    for(u32 effect=0;effect<4;++effect)for(u32 first=0;first<64;++first)for(u32 second=0;second<64;++second)
    for(u32 brightness:{0u,7u,16u})for(bool resolved:{false,true}){
        bool expected=((!first||((effect==2||effect==3)&&brightness))&&(!second||second==63))||
            (effect==1&&(resolved||!first));
        CHECK(AllowsConstantBackdropComposition(first,second,effect,brightness,resolved,15u)==expected);
    }
}

POLICY_TEST(OrdinaryOBJAboveResolvedTextBlendPreservesTiesAndRejectsLowerContributors)
{
    for(u32 layer=0;layer<4;++layer)for(u32 bg=0;bg<4;++bg)for(u32 obj=0;obj<4;++obj)
        CHECK(OBJColorPrioritiesAboveBGs(1u<<obj,1u<<layer,bg<<(layer*2))==(obj<=bg));
    CHECK(OBJColorPrioritiesAboveBGs(3,10,(1u<<2)|(3u<<6)));
    CHECK(!OBJColorPrioritiesAboveBGs(7,10,(1u<<2)|(3u<<6)));
    CHECK(OBJColorPrioritiesAboveBGs(0,15,0));
}

POLICY_TEST(ReconstructedBGEffectAdmissionMatchesOpenGL)
{
    for(u32 effect=0;effect<4;++effect)for(u32 first=0;first<64;++first)
    for(u32 second=0;second<64;++second)for(u32 bg=0;bg<4;++bg)for(bool proof:{false,true})
    {
        const bool completed=effect==1&&(second&(1u<<bg))&&proof;
        const bool expected=(first==0||effect==2||effect==3||completed)&&
            (second==0||second==63||completed);
        CHECK(BGReconstructionEffectsCompatible(first|(effect<<6)|(second<<8),bg,proof)==expected);
    }
    CHECK(BGReconstructionEffectsCompatible(0,2,false));
    CHECK(!BGReconstructionEffectsCompatible(0x444,2,false));
    CHECK(BGReconstructionEffectsCompatible(0x444,2,true));
}

POLICY_TEST(ResolvedTextBGBlendProofPreservesTargetAndOBJRestrictions)
{
    constexpr u32 text=3u,affine=12u,visible=15u;
    for(u32 effect=0;effect<4;++effect)for(u32 first=0;first<128;++first)
    for(u32 second=0;second<128;++second)for(bool unsafe:{false,true})
    {
        const bool expected=effect==1 && first && second && (first&text) && !(first&~text) &&
            (second&(affine|32u)) && !(second&~(affine|32u)) && !unsafe;
        CHECK(HasResolvedTextBGAlphaBlend(visible,text,affine,first,second,effect,unsafe)==expected);
    }
    CHECK(!HasResolvedTextBGAlphaBlend(1,3,12,2,32,1,false)); // hidden target 1
    CHECK(!HasResolvedTextBGAlphaBlend(3,3,12,1,4,1,false)); // hidden affine target 2
    CHECK(HasResolvedTextBGAlphaBlend(3,3,12,1,32,1,false)); // backdrop remains available
}

POLICY_TEST(NativeLayerDiagnosticColorsPreserveFrozenOpenGLMapping)
{
    struct RGB {u32 r,g,b;};
    const auto frozen=[](u32 mask,u32 special)->RGB{
        if(special==1)return {255,0,255};
        switch(mask){case 1:return {255,89,51};case 2:return {51,255,51};case 4:return {51,179,255};
            case 8:return {255,191,51};case 16:return {255,255,51};case 32:return {153,153,153};default:return {255,255,255};}
    };
    for(u32 first=0;first<256;++first)for(u32 second=0;second<256;++second)for(u32 special=0;special<4;++special)
    for(u32 priority:{0u,252u})for(u32 flags:{0u,7u,255u}){
        const auto a=frozen(first,special),b=frozen(second,0);
        const u32 expected=((a.r*3+b.r)/4)|(((a.g*3+b.g)/4)<<8)|(((a.b*3+b.b)/4)<<16)|0xFF000000u;
        CHECK_EQ(DecodeNativeLayerMeta(first|(second<<8)|((special|priority)<<16)|(flags<<24)),expected);
    }
}
POLICY_TEST(NativeLayerCoverageDiagnosticsPreserveBothChannels)
{
    for(u32 top=0;top<256;++top)for(u32 second=0;second<256;++second)
        CHECK_EQ(DecodeNativeLayerCoverage(top|(second<<8)|0x1A9B0000u),top|(second<<8)|0xFF000000u);
}
