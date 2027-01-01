import fs from 'node:fs'
import path from 'node:path'
import {createHash} from 'node:crypto'
import {spawnSync} from 'node:child_process'

const tool=name=>{
    if(!process.env.VULKAN_SDK)return name
    const exe=name+(process.platform==='win32'?'.exe':'')
    for(const folder of ['Bin','bin']){
        const f=path.join(process.env.VULKAN_SDK,folder,exe)
        if(fs.existsSync(f))return f
    }
    return name
}
export function command(name,args,cwd,quiet=false){
    const out=spawnSync(tool(name),args,{cwd,encoding:'utf8',windowsHide:true,maxBuffer:16*1024*1024})
    if(out.error)throw new Error(name+' needs a configured Vulkan SDK. '+out.error.message)
    if(out.status!==0)throw new Error(name+' failed\n'+out.stderr+out.stdout)
    if(!quiet&&out.stderr.trim()&&args[0]!=='-version')console.error(out.stderr.trim())
    return out.stdout+out.stderr
}
export const digest=bytes=>createHash('sha256').update(bytes).digest('hex')

// Compiler cache identity includes its readers. IR module identities depend on
// deliverable bytes, independently of these local invalidation keys.
export function compilerKey(...sources){
    return digest(JSON.stringify([import.meta.url,...sources].map(file=>
        digest(fs.readFileSync(new URL(file),'utf8').replaceAll('\r\n','\n')))))
}
function expect(ok,reason){if(!ok)throw Error(reason)}
// Slang can omit the stage of a ray entry in JSON. Inspect OpEntryPoint
// and retained push constants in the validated module for every stage.
export const models=Object.freeze({vertex:0,fragment:4,compute:5,raygeneration:5313,
    intersection:5314,anyhit:5315,closesthit:5316,miss:5317,callable:5318,task:5364,mesh:5365})
export function checkEntry(code,entry,stage,inspect){
    expect(code.length>=20&&code.length%4===0&&code.readUInt32LE()===0x07230203,'Invalid SPIR-V header')
    let seen=false
    for(let byte=20;byte<code.length;){
        const opcode=code.readUInt16LE(byte),words=code.readUInt16LE(byte+2)
        expect(words&&byte+words*4<=code.length,'Truncated SPIR-V instruction')
        if(opcode===15){
            const end=code.indexOf(0,byte+12)
            expect(!seen&&words>=4&&end>byte+12&&end<byte+4*words&&code.readUInt32LE(byte+4)===models[stage]&&
                code.toString('utf8',byte+12,end)===entry,'SPIR-V stage or entry mismatch '+entry)
            seen=true
        }
        const word=i=>code.readUInt32LE(byte+i*4)
        // OpDecorate SpecId would allow a different value at pipeline creation.
        expect(!(opcode===71&&words===4&&word(2)===1),entry+' shader specializations must be baked')
        if(inspect)inspect(opcode,words,word,byte)
        byte+=words*4
    }
    expect(seen,'Missing SPIR-V entry '+entry)
}
// The render ABI has one variable per slot. Typed compute uses its own
// layout reflection, including aliased scalar/vector ByteAddressBuffer views.
export function interfaceOf(code,entry,stage,visit){
    // Retain only variables surviving dead field and unused helper elimination.
    const variables=new Set(),bindings=new Map(),sets=new Map()
    const inputs=new Set(),locations=new Map()
    let push=false
    checkEntry(code,entry,stage,(opcode,words,word,byte)=>{
        if(visit)visit(opcode,words,word,byte)
        if(opcode===59&&words>=4){ // OpVariable
            const storage=word(3)
            if(storage===1&&stage==='vertex')inputs.add(word(2))
            if(storage===9)push=true // PushConstant
            // UniformConstant, Uniform and StorageBuffer.
            if(storage===0||storage===2||storage===12)variables.add(word(2))
        }else if(opcode===71&&words===4){ // OpDecorate
            if(word(2)===30)locations.set(word(1),word(3)) // Location
            if(word(2)===33)bindings.set(word(1),word(3)) // Binding
            if(word(2)===34)sets.set(word(1),word(3)) // DescriptorSet
        }
    })
    const slots=new Set()
    for(const id of variables){
        const binding=bindings.get(id)
        expect(sets.get(id)===0&&binding!==undefined&&!slots.has(binding),'Expected distinct descriptor bindings in set zero')
        slots.add(binding)
    }
    return {push,slots,inputs:[...inputs].filter(id=>locations.has(id)).map(id=>locations.get(id)).sort((a,b)=>a-b)}
}
