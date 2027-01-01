// The same moving cast and camera are used for every path. History is
// disabled so that a disconnected frame can be compared to unmodified Skin.
import * as shaders from './kernels/programs.js'
import meeting from '../../creation/meeting.js'
import {rig} from '../../authoring/rig.js'
import {rig as other} from '../../authoring/companion.js'
import {asset,buffer,computePlan,elements,jointMap,kernel,paletteOutput,resourceInput,
    retargetJoints,scene,sources,validateCompute,write,type JointSource} from '../../authoring/sdk.js'

type Settings={source:JointSource;mode:'direct'|'track'|'constant'|'reference';axis?:'mirror'|'proper'}
const {source,mode,axis='mirror'}=asset('settings',s=>JSON.parse(s) as Settings)
const lead={position:[10,20,30],rotation:[0,0,1,0]} as const
const guest={position:[-30,15,10],rotation:[0,1,0,0]} as const
const actors=[
    jointMap('$lead',rig,{Head:{...lead,id:41},LeftArm:{...lead,id:7}}),
    jointMap('traveller',other,{Head:{...guest,id:0xfd129ef0},RightHand:{...guest,id:7}})
]

if(false){
    // @ts-expect-error Imported joint identity is a literal union
    jointMap('$lead',rig,{Heda:{...lead,id:1}})
    // @ts-expect-error Numeric stride is not enough to be a matrix
    paletteOutput(buffer('bad',{element:'float4',capacity:1}),[])
    // @ts-expect-error Sensor rotations need four lanes
    jointMap('traveller',other,{Head:{id:1,position:[0,0,0],rotation:[0,0,1]}})
}

function refused(operation:()=>unknown,reason:string){
    try{operation()}catch(e){if(e instanceof Error&&e.message.includes(reason))return;throw e}
    throw Error('Expected rejection of '+reason)
}
function plan(){
    if(mode==='direct')return
    const options={actors,source,axes:axis==='mirror'?[1,3,2] as const:[1,3,-2] as const,metresPerUnit:.01}
    const track=retargetJoints('tracker',options)
    if(mode==='track'){
        const plan=computePlan(track)
        refused(()=>retargetJoints('x',{...options,axes:[1,1,-2]}),'axes')
        refused(()=>retargetJoints('x',{...options,metresPerUnit:0}),'units')
        refused(()=>retargetJoints('x',{...options,source:{...source,stride:12}}),'field range')
        refused(()=>retargetJoints('x',{...options,source:{...source,id:source.position}}),'Overlapping')
        const {palette}=track
        refused(()=>validateCompute({...plan,palette:{...palette,source:{...palette.source,bytes:64}}}),'palette range')
        refused(()=>validateCompute({...plan,steps:plan.steps.slice(0,-1)}),'complete writer')
        refused(()=>scene({...meeting,compute:{...plan,palette:{...palette,actors:[...palette.actors].reverse()}}}),
            'cast order')
        return plan
    }
    const out=track.matrices
    // Full GPU replacement uses no animation input. Reference mode applies
    // independent, exact sensor translations to the unmodified animation.
    const step=mode==='constant'?kernel('identity',{grid:elements(out),ports:{dst:write(out)},
        program:shaders.identity}):
        kernel('reference',{grid:elements(out),ports:{base:resourceInput(sources.skinPalette),dst:write(out)},
            program:{...shaders.reference,defines:{
                LEAD_HEAD:rig.skin.slots.findIndex(s=>s.name==='Head'),
                GUEST_HEAD:rig.skin.joints+other.skin.slots.findIndex(s=>s.name==='Head')
            }}})
    return computePlan({buffers:[out],steps:[step],palette:track.palette})
}
export default scene({...meeting,history:0,compute:plan()})
