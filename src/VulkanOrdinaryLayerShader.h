// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace melonDS
{
inline constexpr const char* VulkanOrdinaryLayerShader = R"(
uint ordinaryTaggedColor(uvec4 values,uint mask,uint special)
{
    uint tag=special==3u?192u|(values.a&31u):special==2u?128u:special==1u?64u|(values.a&31u):mask;
    return packed(values.rgb,RGB6Shift)|(tag<<24u);
}
uint ordinaryColor(vec4 color,uint mask,uint special)
{
    return ordinaryTaggedColor(uvec4(clamp(color,0.0,1.0)*255.0)>>uvec4(2,2,2,3),mask,special);
}
uint ordinaryStoredColor(uint color,uint mask,uint special)
{
    uvec4 bytes=(uvec4(color)>>uvec4(0,8,16,24))&255u;
    return ordinaryTaggedColor(bytes>>uvec4(2,2,2,3),mask,special);
}
uint ordinaryKey(uint mask,uint priority)
{
    return mask==0u?27u:mask==32u?26u:LayerOrderKey(mask==16u?4u:uint(findMSB(mask)),priority);
}
vec4 ordinaryOperandRGBA(uint color)
{
    uint tag=color>>24u;
    uvec3 bytes=(rgb6(color)*255u+31u)/63u;
    uint special=LayerTagSpecial(tag);
    uint alpha=tag==0u?0u:special==1u||special==3u?((tag&31u)*255u+15u)/31u:255u;
    return vec4(vec3(bytes),float(alpha))/255.0;
}

uint composeOrdinarySprite(uint base,uvec4 stack,uint blend,uint factors)
{
    uint meta=stack.z;
    vec4 below=vec4(vec3(rgb6(base)<<2u)/255.0,1.0);
    float coverage=smoothstep(0.15,0.45,float(stack.w&255u)/255.0);
    uint special=(meta>>16u)&3u;
    uint top=ordinaryColor(mix(below,unpackUnorm4x8(stack.x),coverage),16u,special);
    if (special==3u && (blend&(meta&0xff00u))!=0u) {
        // Filtered bitmap alpha can exceed the native coefficient range.
        // Compute's presentation blend uses a signed complement.
        int alpha=int((top>>24u)&31u);
        ivec3 rgb=(ivec3(rgb6(top))*alpha+ivec3(rgb6(base))*(16-alpha)+8)>>4;
        return packed(uvec3(clamp(rgb,ivec3(0),ivec3(63))),RGB6Shift);
    }
    uint effect=LayerColorEffect(16u,(meta>>8u)&255u,special,(top>>24u)&31u,blend,(blend>>6u)&3u,
        factors&31u,(factors>>8u)&31u,(factors>>16u)&31u,(meta&(2u<<24u))!=0u);
    return applyEffect(top,base,effect);
}
)";
}
