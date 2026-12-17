// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <optional>
#include <QJsonObject>
#include <QRect>
#include "types.h"
#include "../../src/frontend/ScreenLayout.h"

namespace melonDS
{
// Geometry for the checked horizontal replay fixture. Production layout math
// stays in ScreenLayout; both same-source GL oracles use the same screen bounds.
struct ScreenReplayLayout
{
    QSize Size;
    std::array<std::array<float,8>,2> Corners;
    std::array<QRect,2> Bounds;

    static std::optional<ScreenReplayLayout> Build(const QJsonObject& settings,QSize actual)
    {
        const int rotation=settings.value("screenRotation").toInt(0),scale=settings.value("windowScale").toInt(1);
        const QSize base=rotation%2?QSize(384,256):QSize(512,192),size=base*scale;
        if(rotation<0||rotation>3||scale<1||scale>2||actual!=size)return std::nullopt;
        ScreenLayout layout;layout.Setup(size.width(),size.height(),screenLayout_Horizontal,
            static_cast<ScreenRotation>(rotation),screenSizing_Even,0,true,false,1,1);
        float transforms[3][6];int kinds[3];if(layout.GetScreenTransforms(transforms[0],kinds)!=2)return std::nullopt;
        ScreenReplayLayout result;result.Size=size;
        for(int screen=0;screen<2;++screen){
            const auto* m=transforms[kinds[0]==screen?0:1];auto& c=result.Corners[screen];
            for(u32 i=0;i<4;++i){const float x=(i&1)*256.f,y=(i>>1)*192.f;
                c[i*2]=x*m[0]+y*m[2]+m[4];c[i*2+1]=x*m[1]+y*m[3]+m[5];}
            const int left=std::min({c[0],c[2],c[4],c[6]}),top=std::min({c[1],c[3],c[5],c[7]});
            const int right=std::max({c[0],c[2],c[4],c[6]}),bottom=std::max({c[1],c[3],c[5],c[7]});
            result.Bounds[screen]=QRect(left,top,right-left,bottom-top);
        }
        return result;
    }
};
}
