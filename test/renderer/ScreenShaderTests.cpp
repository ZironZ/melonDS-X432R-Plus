// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <cstdio>
#include <vector>
#include "types.h"
#include "ScreenGLReference.h"
using namespace melonDS;

int RunGLScreenShaderTests()
{
    const u32 source[]={0xff000000,0xff804020,0xff204080,0xffa080a0};
    u32 cases=0;
    for(u32 size:{2u,3u,4u,7u,13u})for(bool linear:{false,true})for(int strength=0;strength<=4;++strength)for(int ghost=0;ghost<3;++ghost)
    {
        std::vector<u32> before,after;
        const float amount=ScreenEffects::SharpenAmount(strength);
        if(!ScreenGLReference(source,2,2,size,size,linear,amount,before,true,ghost)||
           !ScreenGLReference(source,2,2,size,size,linear,amount,after,false,ghost))return 1;
        if(before!=after)
        {
            const auto p=std::mismatch(before.begin(),before.end(),after.begin()).first-before.begin();
            std::fprintf(stderr,"Screen shader refactor size=%u linear=%d strength=%d ghost=%d at %zu: %08x != %08x\n",
                size,linear,strength,ghost,size_t(p),before[p],after[p]);return 1;
        }
        ++cases;
    }
    std::printf("Screen shader: %u exact comparisons against frozen production OpenGL shader passed\n",cases);
    return 0;
}
