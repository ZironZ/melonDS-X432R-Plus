// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <bitset>
#include "DisplayCaptureLayout.h"
#include "WideCapturePolicy.h"
#include "CaptureCopyTracker.h"
namespace melonDS
{
// Auxiliary presentation provenance only. Native/guest capture pixels remain
// owned by the existing capture implementations. A physical slot cannot be
// recycled while an already observed row still names its completed product.
class WideCaptureHistory
{
public:
    // Four current banks, four earlier row-pinned products, four RAM copies,
    // and one new capture. A display slot encodes slot+1 in four bits.
    static constexpr u32 BaseSlots=9,Slots=BaseSlots+CaptureCopyTracker::Capacity;
    static_assert(Slots<=15);
    struct Token
    {
        u64 Serial=0;
        u32 Slot=Slots,Control=0;
        bool Feedback=false;
        explicit operator bool()const{return Serial&&Slot<Slots;}
    };
    void BeginFrame(){Referenced.reset();if(Active)Pin(Feedback);}
    void Reset(){Banks={};Copies={};Pending={};Feedback={};Active=false;Referenced.reset();}
    void RetainCopy(size_t index,Token token){Copies[index]=token;}
    Token GetCopy(size_t index)const{return Copies[index];}
    void Invalidate(u32 bank,u32 mask)
    {
        if(bank>=4||!(mask&7))return; // full 256x192 products never own the tail block
        Banks[bank]={};
        if(Active&&Feedback&&FeedbackBank==bank){Eligible=false;Feedback={};}
        if(Active&&Layout.Bank==bank){Active=false;Pending={};}
    }
    void Begin(DisplayCaptureLayout layout,u32 control,u32 sourceBAddress=~0u,bool allowDarkRestart=false)
    {
        const bool full=layout.Start==0&&layout.Size==3;
        const auto previous=full?Banks[layout.Bank]:Token{};
        const u32 sourceBank=sourceBAddress/DisplayCaptureLayout::BankBytes;
        const auto source=sourceBank<4?Banks[sourceBank]:Token{};
        Invalidate(layout.Bank,layout.BlockMask());
        Layout=layout;Control=DisplayCaptureLayout::ProductControl(control);Next=0;
        const u32 mode=(control>>29)&3;
        UsesA=mode==0||(mode>=2&&(control&31));
        UsesB=mode==1||(mode>=2&&(control&0x1F00));
        FeedbackBank=sourceBank;Feedback=UsesB?source:Token{};
        const bool tracked=sourceBank<4&&CanUseWideFeedbackSource(control&(1u<<25),bool(source),
            sourceBAddress%DisplayCaptureLayout::BankBytes, bool(source),sourceBank==layout.Bank,source.Serial,source.Serial);
        Restart=allowDarkRestart&&UsesB&&!tracked&&sourceBank<4&&!(control&(1u<<25))&&
            sourceBAddress%DisplayCaptureLayout::BankBytes==0&&
            CanRestartWideFeedback(mode,sourceBank==layout.Bank,control&(1u<<24),control&31);
        Eligible=full&&(DisplayCaptureLayout::IsFullSourceAOnly(control)||(UsesB&&tracked)||Restart);
        Active=true;Pending=previous;
        Pin(Feedback);
    }
    void Record(u32 control,u32 line,bool sourceEligible,u32 sourceBAddress=~0u)
    {
        if(!Active||Control!=DisplayCaptureLayout::ProductControl(control)||line!=Next||line>=192)
        {
            const auto changed=DisplayCaptureLayout::Decode(control);
            Invalidate(changed.Bank,1u<<(changed.RowAddress(line)/DisplayCaptureLayout::BlockBytes));
            Active=false;Pending={};return;
        }
        ++Next;Eligible&=!UsesA||sourceEligible;
        if(UsesB)Eligible&=sourceBAddress==FeedbackBank*DisplayCaptureLayout::BankBytes+line*512&&
            (Restart||(Feedback&&Get(FeedbackBank,true).Serial==Feedback.Serial));
    }
    Token Get(u32 bank,bool allowPending=false)const
    {
        if(bank>=4)return {};
        return Banks[bank]?Banks[bank]:allowPending&&Active&&Layout.Bank==bank?Pending:Token{};
    }
    Token Pin(Token token)
    {
        if(token)Referenced.set(token.Slot);
        return token;
    }
    // Publish only after all rows and their source proofs are complete. The
    // caller invalidates the bank if the subsequent GPU copy cannot be queued.
    bool CanPublish()const{return Active&&Eligible&&Next==192;}
    Token Finish(bool sourceReady,u32 slotLimit=Slots)
    {
        const bool complete=CanPublish()&&sourceReady;
        Active=false;Pending={};
        if(!complete)return {};
        auto used=Referenced;
        if(Feedback)used.set(Feedback.Slot);
        for(const auto& bank:Banks)if(bank)used.set(bank.Slot);
        for(const auto& copy:Copies)if(copy)used.set(copy.Slot);
        for(u32 slot=0;slot<std::min(slotLimit,Slots);++slot)if(!used[slot])
        {
            const Token token{++Serial,slot,Restart?Control&~(3u<<29):Control,UsesB&&!Restart};Banks[Layout.Bank]=token;return token;
        }
        return {};
    }
    u32 ActiveControl()const{return Control;}
    u32 ActiveBank()const{return Layout.Bank;}
    bool IsActive()const{return Active;}
    Token SourceB()const{return Feedback;}
    bool NeedsSourceA()const{return UsesA;}
    bool NeedsDarkRestartProof()const{return Restart;}
private:
    std::array<Token,4> Banks{};
    std::array<Token,CaptureCopyTracker::Capacity> Copies{};
    Token Pending,Feedback;
    std::bitset<Slots> Referenced;
    DisplayCaptureLayout Layout{};
    u64 Serial=0;
    u32 Control=0,Next=0,FeedbackBank=4;
    bool Active=false,Eligible=false,UsesA=false,UsesB=false,Restart=false;
};
}
