// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <functional>
#include <unordered_map>
#include <vector>
#include "types.h"
namespace melonDS
{
// Candidate lookup only. The bounded source owner supplies exact dependency
// comparisons, ages, pins and retirement; this owns no source or GPU lifetime.
// Current revision is first, so ordinary hits do not search revision history.
template<typename Key,typename Hash=std::hash<Key>>
class ArtworkSourceRevisionIndex
{
public:
    u32 FindCurrent(const Key& key)const{
        const auto found=Recent.find(key);return found==Recent.end()?~0u:found->second;
    }
    const std::vector<u32>* FindOlder(const Key& key)const{
        const auto found=Past.find(key);return found==Past.end()?nullptr:&found->second;
    }
    void Touch(const Key& key,u32 slot){
        const auto found=Recent.find(key);
        if(found==Recent.end()){Recent.emplace(key,slot);return;}
        if(found->second==slot)return;
        auto& list=Past[key];list.erase(std::remove(list.begin(),list.end(),slot),list.end());
        list.insert(list.begin(),found->second);found->second=slot;
    }
    void Remove(const Key& key,u32 slot){
        const auto found=Recent.find(key);if(found==Recent.end())return;
        const auto past=Past.find(key);
        if(found->second==slot){
            if(past==Past.end()){Recent.erase(found);return;}
            found->second=past->second.front();past->second.erase(past->second.begin());
        }else if(past!=Past.end()){
            auto& list=past->second;list.erase(std::remove(list.begin(),list.end(),slot),list.end());
        }
        if(past!=Past.end()&&past->second.empty())Past.erase(past);
    }
    void Reset(){Recent.clear();Past.clear();}
private:
    // Keep the ordinary hit identical to the original inline-slot map. A
    // separate history node exists only for keys with older retained revisions.
    std::unordered_map<Key,u32,Hash> Recent;
    std::unordered_map<Key,std::vector<u32>,Hash> Past;
};
}
