// SPIR-V OpTypeImage formats admitted for typed storage. The shader's
// sampled scalar is separate from its packed image storage representation.
const storageFormats=new Map([[1,'rgba32-float'],[2,'rgba16-float'],[3,'r32-float'],[4,'rgba8-unorm'],
    [7,'rg16-float'],[8,'r11g11b10-float'],[9,'r16-float'],[13,'rg8-unorm'],[15,'r8-unorm'],[33,'r32-uint']])

// Additional checks for unbound templates. The ordinary graph compiler
// already has the typed Slang declarations. An installed package may only
// have SPIR-V, so recover the supported scalar/vector and slot shapes here.
export function templateInterface(code){
    const names=new Map(),types=new Map(),pointers=new Map(),vars=new Map()
    const offsets=new Map(),locations=new Map(),bindings=new Map()
    const readonly=new Set(),writeonly=new Set(),strides=new Map()
    const roots=new Map(),paired=new Map(),samples=new Map(),constants=new Map()
    const origin=id=>bindings.get(id)??roots.get(id)
    function visit(op,n,w,start){
        // OpSampledImage links separate descriptors. The consuming opcode
        // distinguishes regular sampling and comparison, even in raw SPIR-V.
        if(n>=4&&[61,65,66,67,70,83].includes(op)){
            const slot=origin(w(3))
            if(slot!==undefined)roots.set(w(2),slot)
            if(op===83&&paired.has(w(3)))paired.set(w(2),paired.get(w(3)))
        }else if(op===86&&n===5)paired.set(w(2),[origin(w(3)),origin(w(4))])
        else if(n>=4&&((op>=87&&op<=94)||op===96||op===97)){
            const [image,sampler]=paired.get(w(3))??[]
            if(image===undefined||sampler===undefined)throw Error('Unresolved image and sampler bindings')
            const compare=[89,90,93,94,97].includes(op)
            samples.set([image,sampler,compare].join(),{image,sampler,compare})
        }
        if(op===5&&n>=3){ // OpName
            const end=code.indexOf(0,start+8)
            if(end>=start+8&&end<start+4*n)names.set(w(1),code.toString('utf8',start+8,end))
        }else if((op===21&&n===4||op===22&&n===3)&&w(2)===32){ // OpTypeInt, OpTypeFloat
            types.set(w(1),{scalar:op===22?'float32':w(3)?'int32':'uint32',lanes:1})
        }else if(op===23&&n===4){ // OpTypeVector
            types.set(w(1),{scalar:types.get(w(2))?.scalar,lanes:w(3)})
        }else if(op===25&&n>=9&&[1,2,3].includes(w(3))){ // OpTypeImage: 2D, 3D, Cube
            if((w(3)!==1&&w(6))||(w(3)===2&&w(5))||(w(3)===3&&w(7)!==1))return
            const scalar=types.get(w(2))?.scalar
            if(scalar==='uint32'||scalar==='float32'){
                const format=storageFormats.get(w(8))
                const writable=format&&((scalar==='uint32')===(format==='r32-uint'))
                const access=w(7)===1?'sample':w(7)===2&&writable?'write':undefined
                types.set(w(1),{access,image:{scalar,array:Boolean(w(5)),ms:Boolean(w(6)),
                    ...(w(3)===1?{}:{dimension:w(3)===2?'3d':'cube'}),
                    ...(access==='write'?{format}:{})}})
            }
        }else if(op===26&&n===2)types.set(w(1),{access:'sampler'})
        else if(op===43&&n===4)constants.set(w(2),w(3)) // OpConstant
        else if(op===28&&n===4)types.set(w(1),{element:w(2),count:constants.get(w(3))})
        else if(op===29&&n===3)types.set(w(1),{runtime:true,element:w(2)})
        else if(op===30&&n>=2)types.set(w(1),{fields:Array.from({length:n-2},(_,i)=>w(i+2))})
        else if(op===32&&n===4)pointers.set(w(1),w(3))
        else if(op===59&&n>=4)vars.set(w(2),{type:pointers.get(w(1)),storage:w(3)})
        else if(op===71&&n>=3||op===72&&n>=4){ // OpDecorate, OpMemberDecorate
            const target=w(1),kind=w(op===71?2:3)
            if(kind===24)readonly.add(target)
            if(kind===25)writeonly.add(target)
            if(op===71&&n===4){
                if(kind===6)strides.set(target,w(3))
                if(kind===30)locations.set(target,w(3))
                if(kind===33)bindings.set(target,w(3))
            }
            if(op===72&&kind===35&&n===5){
                if(!offsets.has(target))offsets.set(target,new Map())
                offsets.get(target).set(w(2),w(4))
            }
        }
    }
    function validate(shader,attributes){
        const check=(valid,reason)=>{if(!valid)throw Error(shader.entry+' template '+reason)}
        let push=0
        for(const [id,{type,storage}] of vars){
            const shape=types.get(type)
            if(storage===9){ // PushConstant
                check(!push&&shape?.fields?.length,'constant structure')
                shape.fields.forEach((field,i)=>{
                    const offset=offsets.get(type)?.get(i),member=types.get(field)
                    check(member?.scalar&&member.lanes>=1&&member.lanes<=4&&
                        (i?offset>=4*push:offset===0)&&offset%4===0,'constant layout')
                    push=offset/4+member.lanes
                })
            }else if(storage===1&&shader.stage==='vertex'&&locations.has(id)){
                const vertex=attributes.find(a=>a.location===locations.get(id))
                check(vertex&&vertex.scalar===shape?.scalar&&vertex.lanes===shape.lanes,'vertex input type')
            }else if(storage===0||storage===2||storage===12){
                const arg=shader.args.find(a=>a.binding===bindings.get(id))
                check(arg&&arg.name===names.get(id),'descriptor name at binding '+bindings.get(id))
                let access=storage===0?shape?.access:undefined
                if(storage===2&&shape?.fields)access='uniform'
                if(storage===12&&shape?.fields?.length===1&&types.get(shape.fields[0])?.runtime&&
                    strides.get(shape.fields[0]))
                    access=readonly.has(id)||readonly.has(type)?'read':'write'
                check(access&&(arg.access===access||access==='write'&&arg.access==='update'&&
                    !writeonly.has(id)&&!writeonly.has(type)),'descriptor access '+arg.name)
            }
        }
        check(push===shader.constants.length,'push constant range')
    }
    function images(){
        const slots=new Map()
        for(const [id,{type,storage}] of vars)if(storage===0){
            const item=types.get(type)
            const shape=item?.element?types.get(item.element):item
            if(shape?.image&&shape.access){
                if(item.element&&!item.runtime&&!item.count)throw Error('Unknown sampled array length')
                slots.set(bindings.get(id),item.element?{...shape.image,count:item.runtime?0:item.count}:shape.image)
            }
        }
        return slots
    }
    function sampling(shader,resources){
        for(const {image,sampler,compare} of samples.values()){
            const state=shader.args.find(a=>a.binding===sampler)
            const source=shader.args.find(a=>a.binding===image)
            const descriptor=state?.sampling
            const comparison=Boolean(descriptor?.compare||state?.sampler==='linear-less-equal')
            if(state?.access!=='sampler'||source?.access!=='sample'||compare!==comparison)
                throw Error(shader.entry+' sampler comparison mismatch')
            if(!resources)continue
            const linear=descriptor?[descriptor.min,descriptor.mag,descriptor.mip].includes('linear')||
                descriptor.anisotropy>1:['linear-clamp','trilinear-repeat'].includes(state.sampler)
            for(const view of source.views??[source.view]){
                const format=resources[view?.index]?.format
                if(compare&&format!=='depth32-float')throw Error(shader.entry+' comparison requires depth')
                if(linear&&format==='r32-uint')throw Error(shader.entry+' filtering integer image')
            }
        }
    }
    return {visit,validate,images,sampling}
}
