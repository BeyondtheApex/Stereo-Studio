// Fixed-size, borrowed values in the native module ABI. Use the same scalar
// widths, field order, enum values and constraints as the wire projection.
// A new pointer, variable-sized record or unsupported constraint must fail
// generation instead of crossing the host boundary implicitly.
import {banner,cppFloat,expect,identifier,refName} from './model.mjs'
import {signature} from './environment.mjs'

const scalar={boolean:'uint32_t',uint32:'uint32_t',safeint:'int64_t',float64:'double',float32:'float'}
const expand=(s,m)=>s.$ref?{...m.defs[refName(s)],...s}:s
const cap=name=>'STUDIO_'+identifier(name).replace(/([a-z])([A-Z])/g,'$1_$2').toUpperCase()

export function native(m) {
    const types=new Set()
    const header=[],bridge=[],layout={}
    function record(name) {
        if(types.has(name))return
        types.add(identifier(name))
        const cpp='wire::'+name, abi='Studio'+name
        if(m.enums[name]){
            header.push('typedef uint32_t '+abi+';')
            for(const [key,index] of Object.keys(m.enums[name]).map((k,i)=>[k,i])){
                const id=cap(name+'_'+key)
                header.push('#define '+id+' '+index+'u')
                bridge.push('static_assert(uint32_t('+cpp+'::'+identifier(key)+')=='+id+');')
            }
            layout[name]=m.enums[name]
            return
        }
        const model=m.models[name],schema=m.defs[name]
        expect(model&&schema?.properties,'No fixed-size ABI record for '+name)
        const lines=[],copy=[],read=[]
        const incoming=name==='RuntimePose'||name==='SharedBufferInfo'||name==='SharedReceipt'
        for(const [field,r] of Object.entries(schema.properties)){
            identifier(field)
            const s=expand(r,m)
            const t=model[field],elem=t?.array??t
            expect(typeof elem==='string','Non-scalar native field '+name+'.'+field)
            const nested=!scalar[elem]
            if(nested)record(elem)
            const type=nested?'Studio'+elem:scalar[elem]
            const optional=!schema.required?.includes(field)&&s.default===undefined
            const array=t.array!==undefined
            const size=array?s.maxItems:1
            expect(!array||(!nested&&Number.isInteger(size)&&size===s.minItems&&size>0&&size<256),
                   'Expected fixed native array '+field)
            const meta=array?expand(s.items,m):s
            const from='src.'+field,to='dst.'+field
            if(optional)lines.push('    uint32_t has_'+field+';')
            lines.push('    '+type+' '+field+(array?'['+size+']':'')+';')
            const a=(optional?'(*'+from+')':from)+(array?'[i]':'')
            const b=to+(array?'[i]':'')
            const loop=array?'for(uint32_t i=0;i<'+size+';++i) ':''
            const cast=m.enums[elem]?'uint32_t('+a+')':nested?'pack('+a+')':a
            copy.push('    '+(optional?'if('+from+'){dst.has_'+field+'=1; ':'')+
                      loop+b+'='+cast+';'+(optional?'}':''))
            ;(layout[name]??=[]).push([field,elem,optional,size,s,meta])
            if(!incoming)continue
            if(m.enums[elem]){
                expect(!optional&&!array&&Object.keys(r).length===1&&r.$ref,
                       'Expected a required, unconstrained native enum '+field)
                read.push('    if('+from+'>='+Object.keys(m.enums[elem]).length+'u)return false;',
                          '    '+to+'=wire::'+elem+'('+from+');')
                continue
            }
            expect(['float32','boolean','uint32','safeint'].includes(elem)&&
                Object.keys(meta).every(k=>['minimum','maximum','type','$ref','default','description'].includes(k))&&
                Object.keys(s).every(k=>['minimum','maximum','type','$ref','default','description','items',
                                        'minItems','maxItems','x-normalize'].includes(k)),
                'Unknown native input constraint '+field)
            const range=(value)=>elem==='float32'?cppFloat(value):String(value)+(elem==='uint32'?'u':'ll')
            const bounds=[...(meta.minimum!==undefined&&!(elem==='uint32'&&meta.minimum===0)?['x>='+range(meta.minimum)]:[]),
                ...(meta.maximum!==undefined&&!(elem==='uint32'&&meta.maximum===0xffffffff)?['x<='+range(meta.maximum)]:[])]
            const check=elem==='boolean'?'x<=1u':bounds.join('&&')
            if(optional)read.push('    if(src.has_'+field+'>1)return false;',
                                   '    if(src.has_'+field+'){'+to+'.emplace();')
            read.push('    '+loop+'{auto x='+from+(array?'[i]':'')+'; '+
                      (check?'if(!('+check+'))return false; ':'')+
                      (optional?'(*'+to+')':to)+(array?'[i]':'')+'='+(elem==='boolean'?'bool(x)':'x')+';}')
            if(optional)read.push('    }')
        }
        header.push('typedef struct '+abi+' {',...lines,'} '+abi+';')
        bridge.push('inline '+abi+' pack(const '+cpp+'& src) noexcept {','    '+abi+' dst{};',...copy,
                    '    return dst;','}')
        if(incoming)bridge.push('inline bool unpack(const '+abi+'& src,'+cpp+'& dst) noexcept {',
                               '    dst={};',...read,'    return true;','}')
    }
    for(const root of ['RecordedPoll','RuntimePose','RuntimePublication','RuntimeSolved','EventType','BehaviorResult','SharedBufferInfo','SharedReceipt'])
        record(root)
    const digest=signature({header,layout})
    const data=[banner,'#pragma once','#include <stdint.h>','#pragma pack(push,8)',
                '#define STUDIO_DATA_ID UINT64_C(0x'+digest.slice(0,16)+')',...header,'#pragma pack(pop)','']
    const glue=[banner,'#pragma once','#include "Native.h"','#include "Outputs.hpp"',
                'namespace studio::native {',...bridge,'}','']
    return {'src/contracts/generated/Native.h':data.join('\n'),
            'src/contracts/generated/Native.hpp':glue.join('\n')}
}
