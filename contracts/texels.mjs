// A native descriptor and the corresponding authoring declaration are
// projections of one logical texel format. No runtime string conversion.
import {banner,expect,identifier,quote} from './model.mjs'

export function texels(m) {
    const js=[banner,'export const texels={']
    const cpp=[banner,'#pragma once','#include "Outputs.hpp"','#include <vulkan/vulkan.h>',
        '#include <stdexcept>','namespace studio::contract {',
        'struct Texel { VkFormat format; wire::BufferScalar scalar; uint32_t lanes, bytes; };',
        'inline constexpr Texel texel(wire::TexelFormat value){',
        '    using enum wire::TexelFormat;','    switch(value){']
    const reflection=[banner,'#pragma once','#include "Texels.hpp"','#include <spirv_reflect.h>',
        'namespace studio::contract {',
        'inline constexpr SpvImageFormat imageFormat(wire::TexelFormat value){',
        '    using enum wire::TexelFormat;','    switch(value){']
    for(const [name,value] of Object.entries(m.enums.TexelFormat)){
        const match=/^(r|rgba)(8|16|32)-(uint|sint|float|unorm)$/.exec(value)
        expect(match,'Unsupported texel format '+value)
        const [,channels,bits,kind]=match
        const scalar=kind==='uint'?'UInt':kind==='sint'?'Int':'Float'
        const lanes=channels.length
        const format=channels.toUpperCase().split('').map(c=>c+bits).join('')+
            '_'+(kind==='float'?'SFLOAT':kind.toUpperCase())
        const spelling=channels+bits+({uint:'ui',sint:'i',float:'f',unorm:''})[kind]
        expect(identifier(name).toLowerCase()===spelling,'Inconsistent SPIR-V name '+name)
        js.push('    '+quote(value)+':'+quote({type:scalar.toLowerCase()+(lanes===1?'':lanes),
            spelling,lanes,bytes:lanes*Number(bits)/8})+',')
        cpp.push('    case '+name+':return {VK_FORMAT_'+format+',wire::BufferScalar::'+scalar+','+lanes+','+lanes*Number(bits)/8+'};')
        reflection.push('    case '+name+':return SpvImageFormat'+name+';')
    }
    for(const lines of [cpp,reflection])
        lines.push('    }','    throw std::invalid_argument("Invalid texel format");','}','}','')
    js.push('} as const','')
    return {'authoring/generated/texels.ts':js.join('\n'),
        'src/contracts/generated/Texels.hpp':cpp.join('\n'),
        'src/contracts/generated/SpirvImages.hpp':reflection.join('\n')}
}
