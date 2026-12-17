// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <limits>
#include "types.h"
namespace melonDS
{
// Resource-independent source-policy identities. Raw wrap/clamp products keep
// their established IDs. Extra prepared variants share the owner's GPU budget,
// revision age and pinning; this component owns no storage or GPU lifetime.
template<u32 Sources,u32 PreparedVariants>
class ArtworkReconstructionVariants
{
public:
    static constexpr u32 NoPolicy=~0u,NoProduct=~0u,RawProducts=Sources*2,Capacity=RawProducts+PreparedVariants;
    struct Selection {u32 Id=NoProduct;bool Replaced=false;};
    struct Key {
        u32 Source=NoProduct;u64 Policy=NoPolicy;bool Clamp=false;
        bool operator==(const Key& other)const{return Source==other.Source&&Policy==other.Policy&&Clamp==other.Clamp;}
    };
    Key Get(u32 id)const
    {
        if(id<RawProducts)return {id/2,NoPolicy,(id&1u)!=0};
        return id<Capacity?Variants[id-RawProducts].Identity:Key{};
    }
    u32 Find(u32 source,bool clamp,u64 policy)const
    {
        if(source>=Sources)return NoProduct;
        if(policy==NoPolicy)return source*2+u32(clamp);
        const Key key{source,policy,clamp};
        for(u32 i=0;i<PreparedVariants;++i)if(Variants[i].Identity==key)return RawProducts+i;
        return NoProduct;
    }
    template<typename Pinned>
    Selection Resolve(u32 source,bool clamp,u64 policy,u64 age,Pinned pinned)
    {
        if(source>=Sources)return {};
        if(policy==NoPolicy)return {source*2+u32(clamp),false};
        const Key key{source,policy,clamp};u32 selected=NoProduct;u64 oldest=std::numeric_limits<u64>::max();
        for(u32 i=0;i<PreparedVariants;++i){
            auto& variant=Variants[i];
            if(variant.Identity==key){variant.Used=age;return {RawProducts+i,false};}
            if(!pinned(RawProducts+i)&&(selected==NoProduct||
                (variant.Identity.Source==NoProduct&&Variants[selected].Identity.Source!=NoProduct)||
                (variant.Identity.Source!=NoProduct&&Variants[selected].Identity.Source!=NoProduct&&variant.Used<oldest))){
                selected=i;oldest=variant.Used;
            }
        }
        if(selected==NoProduct)return {};
        Variants[selected]={key,age};HasPrepared=true;
        return {RawProducts+selected,true};
    }
    template<typename Invalidate>
    void InvalidateSource(u32 source,Invalidate invalidate)
    {
        if(source>=Sources)return;
        invalidate(source*2);invalidate(source*2+1);
        if(HasPrepared)for(u32 i=0;i<PreparedVariants;++i)if(Variants[i].Identity.Source==source){
            invalidate(RawProducts+i);Variants[i]={};
        }
    }
    void Reset(){Variants={};HasPrepared=false;}
private:
    struct Variant {Key Identity{};u64 Used=0;};
    std::array<Variant,PreparedVariants> Variants{};
    bool HasPrepared=false;
};
}
