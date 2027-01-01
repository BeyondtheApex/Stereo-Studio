// A library of ordinary compute steps, not another runtime node type.
// All names, sparse IDs, sensor axes and calibration are resolved offline.
import {buffer,elements,fill,groups,kernel,paletteOutput,read,resourceInput,
    skinMatrix,sources,update,write,type PublicationPort} from './compute.js'
import {jointIndex,jointApply} from './kernels/programs.js'
import type {PaletteActor} from './generated/wire.js'

type XYZ=readonly [number,number,number]
type XYZW=readonly [number,number,number,number]
type Axis=-3|-2|-1|1|2|3
type Rig={readonly skin:{readonly joints:number;readonly slots:readonly {name:string;pivot:XYZ}[]}}
type Mapping={readonly id:number;readonly position:XYZ;readonly rotation:XYZW}
type Actor={actor:string;skin:Rig['skin'];map:Readonly<Partial<Record<string,Mapping>>>}

// Source positions and XYZW rotations are global sensor-space values.
// Per-target calibration is the sensor's reference pose, in its own units.
export function jointMap<const R extends Rig>(actor:string,rig:R,
    map:NoInfer<Readonly<Partial<Record<R['skin']['slots'][number]['name'],Mapping>>>>):Actor{
    for(const joint of Object.keys(map))
        if(!joint||!rig.skin.slots.some(s=>s.name===joint))throw Error('Unknown skin joint '+joint)
    return {actor,skin:rig.skin,map}
}

// A producer can supply these byte offsets from its own ABI. Other fields
// and padding have no significance to this operator.
export type JointSource=PublicationPort&{
    stride:number;id:number;position:number;rotation:number;valid?:number
}
function check(s:JointSource){
    if(!Number.isSafeInteger(s.stride)||s.stride<4||s.stride%4||s.stride>0xffffffff)
        throw Error('Invalid joint stride')
    const words=new Set<number>()
    const fields=[[s.id,1],[s.position,3],[s.rotation,4]] as [number,number][]
    if(s.valid!==undefined)fields.push([s.valid,1])
    for(const [offset,n] of fields){
        if(!Number.isInteger(offset)||offset%4||offset<0||offset+4*n>s.stride)throw Error('Invalid joint field range')
        for(let j=0;j<n;++j){
            const word=offset+4*j
            if(words.has(word))throw Error('Overlapping joint fields')
            words.add(word)
        }
    }
}
export function retargetJoints(name:string,spec:{
    source:JointSource;actors:readonly Actor[]
    /** Target XYZ in signed 1-based source axes, e.g. [+1,+3,-2]. Reflections are legal. */
    axes:readonly [Axis,Axis,Axis];metresPerUnit:number
}){
    const {source:s,axes,metresPerUnit:scale}=spec
    check(s)
    if(!(Math.fround(scale)>0&&Number.isFinite(Math.fround(scale))))throw Error('Invalid joint units')
    if(axes.length!==3||new Set(axes.map(Math.abs)).size!==3||
       axes.some(a=>!Number.isInteger(a)||Math.abs(a)<1||Math.abs(a)>3))throw Error('Invalid joint axes')
    const inverse:number[]=[]
    axes.forEach((a,i)=>inverse[Math.abs(a)-1]=Math.sign(a)*(i+1))
    const packets=resourceInput({source:s.source,format:s.format,stride:s.stride})
    const ids=Array.from(new Set(spec.actors.flatMap(a=>Object.values(a.map).map(p=>{
        if(!p||!Number.isInteger(p.id)||p.id<0||p.id>0xffffffff)throw Error('Invalid joint identifier')
        return p.id
    })))).sort((a,b)=>a-b)
    if(!ids.length)throw Error('No retargeted joints')
    const indices=new Map(ids.map((id,i)=>[id,i]))
    const keys=buffer(name+'Keys',{element:'uint',capacity:ids.length,life:'static',initial:ids})
    const rows=buffer(name+'Rows',{element:'uint',capacity:ids.length})
    const actors:PaletteActor[]=[]
    const links:[number,number][]=[],data:{pivot:XYZW;origin:XYZW;inverse:XYZW}[]=[]
    const unused=0xffffffff
    for(const a of spec.actors){
        const anchors=[]
        if(!Number.isInteger(a.skin.joints)||a.skin.joints<1||a.skin.slots.length>a.skin.joints||
           a.skin.joints+links.length>16777216/8)throw Error('Invalid or oversized skin mapping')
        for(let i=0;i<a.skin.joints;++i){
            const slot=a.skin.slots[i]
            const m=slot&&Object.hasOwn(a.map,slot.name)?a.map[slot.name]:undefined
            if(!slot||!m){links.push([unused,unused]);continue}
            const [x,y,z,w]=m.rotation
            const length=Math.hypot(x,y,z,w)
            if(!(length>1e-6&&Number.isFinite(length)))throw Error('Invalid joint reference rotation')
            anchors.push({index:i,name:slot.name,pivot:[...slot.pivot]})
            links.push([data.length,indices.get(m.id)!])
            data.push({pivot:[...slot.pivot,0],origin:[...m.position,scale],
                inverse:[-x/length,-y/length,-z/length,w/length]})
        }
        actors.push({actor:a.actor,joints:a.skin.joints,anchors:anchors.length?anchors:undefined})
    }
    const route=buffer(name+'Route',{element:'uint2',life:'static',capacity:links.length,initial:links})
    const table=buffer(name+'Bind',{element:{pivot:'float4',origin:'float4',inverse:'float4'},
        life:'static',capacity:data.length,initial:data})
    const matrices=buffer(name+'Palette',{element:skinMatrix,capacity:links.length,life:'slot'})
    const lanes=jointIndex.threads.x,blocks=Math.ceil(ids.length/lanes)
    const clear=fill(name+'Clear',rows)
    // Work scales with incoming rows. A sparse or very large ID never
    // indexes memory directly. Every duplicate is ambiguous, in any order.
    const index=kernel(name+'Index',{grid:groups(blocks),after:[clear.name],
        ports:{packets,keys:read(keys),rows:update(rows)},params:{keysN:ids.length},
        program:{...jointIndex,defines:{GRID_WIDTH:blocks*lanes,ID_OFFSET:s.id}}})
    const apply=kernel(name+'Apply',{grid:elements(matrices),after:[index.name],
        ports:{packets,base:resourceInput(sources.skinPalette),rows:read(rows),route:read(route),
            table:read(table),result:write(matrices)},
        program:{...jointApply,defines:{
            WORLD_X:axes[0],WORLD_Y:axes[1],WORLD_Z:axes[2],
            SENSOR_X:inverse[0]!,SENSOR_Y:inverse[1]!,SENSOR_Z:inverse[2]!,
            POSITION_OFFSET:s.position,ROTATION_OFFSET:s.rotation,
            ...(s.valid===undefined?{}:{VALID_OFFSET:s.valid})
        }}})
    return {buffers:[keys,rows,route,table,matrices],steps:[clear,index,apply],
        palette:paletteOutput(matrices,actors),matrices}
}
