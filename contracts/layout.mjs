import { banner,cppFloat,identifier,expect } from './model.mjs'
import { signature } from './environment.mjs'

// Deliberately narrow std140/std430 intersection. A new packed type needs
// a layout rule and a reflection test before it is admitted.
const kinds={
    Float4:{base:'float32',cpp:'glm::vec4',slang:'float4',spv:'vec4',bytes:16},
    Uint4:{base:'uint32',cpp:'glm::uvec4',slang:'uint4',spv:'uvec4',bytes:16},
    Matrix4:{base:'Float4',cpp:'glm::mat4',slang:'float4x4',spv:'mat4',bytes:64}
}
// A matrix in an authored structured buffer has named columns. Derive
// both its TS layout and the checked native field order from Matrix4.
const matrixColumns=gpu=>Array.from({length:gpu.primitives.Matrix4.count},(_,i)=>'c'+i)
const stages={
    FilterScene:'defined(STUDIO_FILTER) || defined(STUDIO_SURFACE)',
    ExtendedScene:'defined(STUDIO_SURFACE)'
}
export function layout({abi,primitives,records}) {
    const types={}
    expect(Number.isInteger(abi.version)&&Number.isInteger(abi.oldest)&&abi.oldest>0&&
        abi.version>=abi.oldest&&abi.version<=0xffffffff,'Invalid renderer ABI interval')
    for(const [name,v] of Object.entries(primitives))
        expect(kinds[name]?.base===v.type&&v.count===4,'Unknown GPU primitive '+name)
    for(const [name,r] of Object.entries(records)){
        identifier(name)
        if(r.base)expect(stages[name]&&types[r.base],'Bad stage prefix '+name)
        const fields=[]
        let bytes=types[r.base]?.bytes??0
        for(const f of r.fields){
            identifier(f.name)
            const kind=kinds[f.type],t=kind??types[f.type]
            expect(t&&(kind?primitives[f.type]:true),'Unknown GPU type '+f.type)
            expect(f.count===undefined||(Number.isSafeInteger(f.count)&&f.count>=1&&f.count<=65535),'Invalid GPU array length')
            if(f.initial!==undefined)expect(!f.count&&f.type==='Float4'&&Array.isArray(f.initial)&&
                f.initial.length===4&&f.initial.every(Number.isFinite),'Unsupported GPU initializer')
            fields.push({name:f.name,type:f.type,offset:bytes,count:f.count,
                stride:f.count?t.bytes:undefined,spv:kind?.spv??f.type})
            bytes+=t.bytes*(f.count??1)
        }
        expect(bytes>0&&bytes<=65536,'Unsupported GPU layout extent '+name)
        types[name]={base:r.base,bytes,fields}
    }
    expect(types.ExtendedScene?.base==='FilterScene'&&types.FilterScene?.base==='SceneData','Missing scene prefix')
    const widths=['eyeVP','eyes','inverseVP'].map(k=>[...types.SceneData.fields,...types.FilterScene.fields].find(f=>f.name===k)?.count)
    expect(widths[0]&&widths.every(n=>n===widths[0]),'Inconsistent physical batch widths')
    const digest=signature(JSON.parse(JSON.stringify(types)))
    return {abi,digest,types}
}
function emitCpp(gpu,plan){
    const lines=[]
    for(const [name,type] of Object.entries(plan.types)){
        const fields=type.base?[{name:'core',type:'SceneData',offset:0},...plan.types.FilterScene.fields,
            ...name==='ExtendedScene'?type.fields:[]]:type.fields
        lines.push('struct alignas(16) '+name+' {')
        for(const f of fields){
            const v=kinds[f.type]?.cpp??f.type
            const cpp=f.count?'std::array<'+v+','+f.count+'>':v
            const init=gpu.records[name].fields.find(v=>v.name===f.name)?.initial
            lines.push('    '+cpp+' '+f.name+'{'+(init?init.map(cppFloat).join(', '):'')+'};')
        }
        lines.push('};','static_assert(std::is_standard_layout_v<'+name+'> && std::is_trivially_copyable_v<'+name+'>);',
            'static_assert(alignof('+name+')==16 && sizeof('+name+')=='+type.bytes+');')
        for(const f of fields)lines.push('static_assert(offsetof('+name+','+f.name+')=='+f.offset+');')
        lines.push('')
    }
    const columns=matrixColumns(gpu)
    lines.push('inline constexpr std::array<std::string_view, '+columns.length+'> skinMatrixColumns{'+
        columns.map(c=>JSON.stringify(c)).join(', ')+'};')
    const vertex=plan.types.SurfaceVertex.fields
    expect(vertex.length>0&&vertex.every(f=>f.type==='Float4'&&!f.count),
        'A new vertex input format requires a reflected consumer')
    lines.push('inline constexpr std::array<std::string_view, '+vertex.length+'> surfaceVertexMembers{'+
        vertex.map(f=>JSON.stringify(f.name)).join(', ')+'};')
    return banner+`#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>
#include <glm/glm.hpp>

namespace studio::contract::gpu {
inline constexpr std::uint32_t version=${plan.abi.version}, oldest=${plan.abi.oldest};
inline constexpr std::string_view digest="${plan.digest}";
${lines.join('\n')}
}
`
}
function emitSlang(gpu){
    const lines=[]
    function write(record){
        for(const f of record.fields){
            const t=kinds[f.type]?.slang??f.type
            const desc=f.doc?' // '+f.doc.replace(/\s+/g,' '):''
            lines.push('    '+t+' '+f.name+(f.count?'['+f.count+']':'')+';'+desc)
        }
    }
    for(const [name,record] of Object.entries(gpu.records)){
        if(record.base)continue
        lines.push('struct '+name+' {')
        write(record)
        if(name==='SceneData')for(const [stage,test] of Object.entries(stages)){
            lines.push('#if '+test)
            write(gpu.records[stage])
            lines.push('#endif')
        }
        lines.push('};')
    }
    return banner+lines.join('\n')+'\n'
}
export function layouts(model){
    const gpu=model.gpu,plan=layout(gpu)
    return {
        'src/contracts/generated/Gpu.hpp':emitCpp(gpu,plan),
        'authoring/generated/geometry.ts':banner+'export const surfaceVertex = '+
            JSON.stringify(Object.fromEntries(plan.types.SurfaceVertex.fields.map(f=>[f.name,kinds[f.type].slang])))+
            ' as const\nexport const skinMatrix = '+
            JSON.stringify(Object.fromEntries(matrixColumns(gpu).map(c=>[c,kinds[gpu.primitives.Matrix4.type].slang])))+
            ' as const\n',
        'shaders/sceneLayout.slangh':emitSlang(gpu),
        'contracts/generated/gpu.json':JSON.stringify(plan,null,2)+'\n'
    }
}
