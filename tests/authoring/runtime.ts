import {parallel,sequence,hold,keyframes,tween,graph,validate,type StudioIR,type Handle,properties,
        axisAngle} from '../../authoring/sdk.js'
import {rig} from '../../authoring/rig.js'
import {rig as other} from '../../authoring/companion.js'
import {walk,turn,sit,stand,choreography} from '../../authoring/motionlib/index.js'
import {retarget,remapRotation} from '../../authoring/motionlib/retarget.js'
import original from '../../authoring/studio.js'

function reject(reason:string,body:()=>unknown):void{
    let failed=false
    try{body()}catch(e){
        if(!(e instanceof Error)||!e.message.includes(reason))throw e
        failed=true
    }
    if(!failed)throw new Error('expected rejection: '+reason)
}
function bad(reason:string, f:(ir:StudioIR)=>void){
    const ir=JSON.parse(JSON.stringify(original)) as StudioIR
    f(ir)
    reject(reason,()=>validate(ir))
}
// The sequence owner and each actor use the same generated record.
import {schedule,checkTimeMap} from '../../authoring/scene/sequence.js'
import {limits} from '../../authoring/generated/properties.js'
for (const name of ['a'.repeat(96),'\u{1F310}'.repeat(96),'e\u0301'.repeat(48)]){
    const ok=schedule({markers:[{at:0,name}]})
    if(ok.markers[0].name!==name)throw new Error('Marker spelling changed')
    reject('markers/0/name',()=>schedule({markers:[{at:0,name:name+'x'}]}))
}
reject('markers/0/cut',()=>schedule({markers:[{at:0,name:'x',cut:1}]} as never))
reject('markers/0/extra',()=>schedule({markers:[{at:0,name:'x',extra:true}]}))
reject('unique',()=>schedule({markers:[{at:0,name:'x'},{at:.1,name:'x'}]}))
reject('time/1/at',()=>schedule({time:[{at:0,animation:0},{at:0,animation:1}]}))
reject('time/1/extra',()=>schedule({time:[{at:0,animation:1},{at:1,animation:0,extra:4}]}))
reject('time/1/animation',()=>checkTimeMap([{at:0,animation:1},{at:1,animation:1.01}],{scene:2,local:1}))
const many=Array.from({length:limits.maxActorTime},(_,i)=>({at:i/limits.maxActorTime,animation:i%3}))
checkTimeMap(many,{scene:1,local:2})
many.push({at:1,animation:0})
reject('time keys',()=>checkTimeMap(many,{scene:1,local:2}))
schedule({time:many})

const bank={id:'gestures',asset:'assets/characters/gestures.gltf'}
for(const clip of [false,'',-1,.5,4294967296,null,{},[]])
    bad('skeleton/clips/0/clip',x=>x.skeleton={clips:[{clip:clip as never,start:0,end:1}]})
bad('skeleton/clips/0/mask/1',x=>x.skeleton={clips:[{clip:0,start:0,end:1,mask:['Head','']}]})
bad('skeleton/clips/0/unused',x=>x.skeleton={clips:[{clip:1,start:0,end:1,unused:2} as never]})
bad('skeleton/clips/0/loop',x=>x.skeleton={clips:[{clip:1,start:0,end:1,loop:0 as never}]})
bad('skeleton/clips/0/includeEnd',x=>x.skeleton={clips:[{clip:1,start:0,end:1,includeEnd:0 as never}]})
validate({...original,skeleton:{clips:[
    {clip:'walk',start:0,end:1,includeEnd:false},
    {clip:0,start:1,end:2}
]}})
const gesture={source:bank.id,clip:'wave',start:0,end:1}
bad('unknown motion source',x=>x.skeleton={clips:[gesture]})
bad('unused motion source',x=>x.skeleton={sources:[bank]})
bad('invalid motion source id',x=>x.skeleton={sources:[bank,bank]})
bad('invalid asset path',x=>x.skeleton={sources:[{...bank,asset:'assets/../bad.glb'}]})
bad('skeleton/sources/0/scale',x=>x.skeleton={sources:[{...bank,scale:0}]})
for(const id of ['', 'xx!', 'a\n', 'a'.repeat(65), 'xé'])
    bad('skeleton/sources/0/id',x=>x.skeleton={sources:[{...bank,id}]})
bad('skeleton/sources/0/extra',x=>x.skeleton={sources:[{...bank,extra:4} as never]})
bad('skeleton/sources/0/translation',x=>x.skeleton={sources:[{...bank,translation:'bad' as never}]})
for(const joints of [null,[],{},{'':'target'},{src:''},{src:null},{src:1}])
    bad('skeleton/sources/0/joints',x=>x.skeleton={sources:[{...bank,joints:joints as never}]})
const largeMap=Object.fromEntries(Array.from({length:4096},(_,i)=>['src'+i,'dst'+i]))
const longAsset='\u{1F310}'.repeat(1020)+'.glb'
const longId='a'.repeat(64)
validate({...original,skeleton:{sources:[{id:longId,asset:longAsset,joints:largeMap}],clips:[{...gesture,source:longId}]}})
bad('skeleton/sources/0/asset',x=>x.skeleton={sources:[{...bank,asset:'x'+longAsset}]})
bad('skeleton/sources/0/joints',x=>x.skeleton={sources:[{...bank,joints:{...largeMap,overflow:'too many'}}]})
bad('skeleton/sources must NOT have more than 32 items',x=>x.skeleton={sources:Array(limits.maxMotionSources+1).fill(bank)})
bad('invalid source joint mapping',x=>x.skeleton={sources:[{...bank,joints:{Chest:'Head',Neck:'Head'}}]})
bad('rootMotion requires',x=>x.skeleton={clips:[{clip:0,start:0,end:1,rootMotion:'extract'}]})
bad('requires override',x=>x.skeleton={sources:[bank],clips:[{...gesture,rootMotion:'extract',mode:'additive'}]})
bad('conflicting extracted',x=>x.skeleton={sources:[bank],clips:[{...gesture,rootMotion:'extract'}],
    locomotion:{root:[{t:0,position:[0,0,0]}]}})
// @ts-expect-error Intentionally exercise validation of untyped imported JSON.
bad('nonempty object',x=>x.world={})
// @ts-expect-error Arrays are invalid sequence objects in raw IR.
bad('must be an object',x=>x.sequence=[])
bad('scalar value',x=>x.skeleton={fingers:[{target:'left.index',keys:[{t:0,value:1.5}]}]})
bad('optional',x=>x.skeleton={expressions:[
    // @ts-expect-error raw import cannot set optional to a truthy string
    {target:'jawOpen',optional:'yes',keys:[{t:0,value:.5}]}
]})
bad('optional',x=>x.skeleton={fingers:[
    // @ts-expect-error unknown fingers must remain fatal
    {target:'left.index',optional:true,keys:[{t:0,value:.5}]}
]})
bad('duplicate scalar',x=>x.skeleton={expressions:[
    {target:'jawOpen',keys:[{t:0,value:.5}]},{target:'jawOpen',keys:[{t:1,value:.3}]}
]})
bad('scalar keys must increase',x=>x.skeleton={expressions:[
    {target:'jawOpen',keys:[{t:1,value:.5},{t:1,value:.3}]}
]})
bad('missing locomotion',x=>x.skeleton={locomotion:{}})
bad('release the foot',x=>x.skeleton={locomotion:{left:[
    {t:0,position:[.11,0,0],plant:true},{t:1,position:[.11,0,.4]}
]}})
bad('weighted knee',x=>x.skeleton={locomotion:{right:[{t:0,position:[0,0,0],kneeWeight:1}]}})
bad('full weight',x=>x.skeleton={locomotion:{right:[{t:0,position:[0,0,0],plant:true,weight:.4}]}})
reject('stand before',()=>choreography(rig,[sit(),turn(.45)]))
reject('not seated',()=>choreography(rig,[stand()]))
reject('step length',()=>choreography(rig,[walk(1,{stepLength:.9})]))
reject('hand clearance',()=>choreography({...rig,handClearance:Number.NaN},[walk(1)]))
// Turn through both directions, change the sampling rate and step timing.
// A compatible next foot continues the arm swing through the gather. Reusing
// the same foot instead starts a new wave from neutral.
for(const facing of [-1,1])for(const hz of [12,30,60,120]){
    const first=facing>0?'left':'right'
    const same=facing>0?'right':'left'
    const angle=facing*Math.PI/2
    const make=(foot:'left'|'right')=>choreography(rig,[
        turn(angle,{stepTime:.36}),walk(1.1,{first:foot,stepTime:.45})
    ],{hz})
    const joined=make(first)
    const paused=make(same)
    const boundary=joined.sections[0]!.end
    const armAtJoin=(score:typeof joined)=>{
        const right=score.skeleton.bones!.find(x=>x.joint==='RightArm')!
        const key=right.keys.find(k=>Math.abs(k.t-boundary)<1e-6)!
        return Math.abs(key.value[0])
    }
    if(armAtJoin(joined)<.025||armAtJoin(paused)>1e-6)throw new Error('stride transition lost foot phase')
    if(Math.abs(joined.duration-3.24)>1e-5||Math.abs(joined.root[0]-facing*1.1)>1e-5||
       Math.abs(joined.yaw-angle)>1e-6)throw new Error('stride timing or destination changed')
    const landing=joined.skeleton.locomotion!.root!.find(k=>Math.abs(k.t-boundary)<1e-6)!
    if(Math.abs(landing.yaw!-angle)>.00001)throw new Error('turn did not end on heading')
    validate({...original,duration:8,skeleton:joined.skeleton})
}
const alternate=choreography(rig,[turn(-Math.PI/2),walk(-.80,{first:'right'}),sit(1,{height:.46}),stand()])
if(Math.abs(alternate.root[0]-.8)>.0001||alternate.seated)throw new Error('relative reverse path')
validate({...original,duration:Math.max(alternate.duration,8),skeleton:retarget(rig,other,alternate.skeleton)})
const q=axisAngle([.5,.3,.1],.18)
for(const additive of [false,true]) {
    const result=remapRotation(remapRotation(q,rig.rest.Head,other.rest.Head,additive),
        other.rest.Head,rig.rest.Head,additive)
    const dot=q.reduce((sum,x,i)=>sum+x*result[i]!,0)
    if(Math.abs(Math.abs(dot)-1)>1e-6)throw new Error('bind-space retarget round trip')
}
bad('invalid asset path',x=>x.skeleton={asset:'../outside.glb'})
bad('duplicate mask root',x=>x.skeleton={clips:[{clip:'walk',start:0,end:1,mask:['Arm','Arm']}]})
bad('fades exceed',x=>x.skeleton={clips:[{clip:0,start:0,end:1,fadeIn:.51,fadeOut:.50}]})
bad('speed',x=>x.skeleton={clips:[{clip:0,start:0,end:1,speed:-16.5}]})
bad('skeleton/bones/0/keys must NOT have fewer than 1 items',x=>x.skeleton={bones:[{joint:'Head',keys:[]}]})
bad('duplicate or missing joint',x=>x.skeleton={bones:[
    {joint:'Head',keys:[{t:1,value:[0,0,0,1]}]},
    {joint:'Head',keys:[{t:0,value:[0,0,0,1]}]}
]})
bad('increase at float',x=>x.skeleton={bones:[{joint:'Head',keys:[
    {t:2,value:[0,0,0,1]},{t:2+1e-9,value:[0,0,0,1]}
]}]})
bad('exactly one capture',x=>x.nodes=x.nodes.filter(n=>n.op!=='capture'))
bad('duplicate node',x=>x.nodes[1]!.id=x.nodes[0]!.id)
bad('wrong resource',x=>x.nodes[9]!.inputs=['grade'])
bad('missing node',x=>x.nodes[2]!.inputs=['absent'])
bad('unknown value',x=>x.nodes[0]!.op='bad' as 'grade')
bad('cycle',x=>x.nodes[0]!.inputs=['out'])
bad('unique output path',x=>x.nodes[8]!.inputs=['grade'])
bad('left and right',x=>x.views!.reverse())
bad('start at zero',x=>x.timeline[0]!.t=.1)
bad('increase strictly',x=>x.timeline[3]!.t=x.timeline[2]!.t)
bad('timeline/2/position/2',x=>x.timeline[2]!.position=[0,1,NaN])
bad('exposure',x=>x.output.exposureEV=Infinity)
bad('black level',x=>x.output.blackLevel=4095)
bad('cfa',x=>x.output.cfa='RGB' as 'RGGB')
bad('on/0/value',x=>x.on=[{event:'enter',action:'pulse',value:3}])
bad('on/1/value',x=>x.on=[{event:'grab',action:'pulse',value:.5},{event:'enter',action:'style',value:4}] as never)
bad('on/0/action',x=>x.on=[{event:'enter',action:'unset',value:1}] as never)
bad('on/0/value',x=>x.on=[{event:'enter',action:'capture'}] as never)
bad('on/0/mis~1typed~0key\\n',x=>x.on=[{event:'enter',action:'capture',value:1,['mis/typed~key\n']:1}] as never)
bad('output/extra',x=>Object.assign(x.output,{extra:1}))
bad('unknown property',x=>Object.assign(x,{callback:'function() {}'}))
bad('duplicate track',x=>{
    const track=keyframes('camera.yaw',[{t:0,value:1}]).tracks[0]!
    x.tracks=[track,track]
})
bad('wrong',x=>{
    const track=keyframes('camera.yaw',[{t:0,value:1}]).tracks[0]!
    x.tracks=[Object.assign(track,{target:'wrong.key'}) as unknown as typeof track]
})
reject('zero quaternion',()=>keyframes('actor.leftRotation',[{t:0,value:[0,0,0,0]}]))
reject('nonzero',()=>keyframes('light.direction',[{t:0,value:[0,0,0]}]))
reject('camera.ipd',()=>tween('camera.ipd',{from:.064,to:.14,duration:1}))
reject('actor.leftWeight',()=>tween('actor.leftWeight',{from:0,to:Math.max(2,3),duration:1}))
reject('multiple writers',()=>parallel(
    tween('style.exposure',{from:0,to:1,duration:1}),tween('style.exposure',{from:0,to:2,duration:1})
))
reject('ambiguous',()=>sequence(
    tween('camera.yaw',{from:0,to:1,duration:2}),tween('camera.yaw',{from:0,to:2,duration:1})
))
let fromOther:Handle<'surface'>
const nodes=graph(g=>{
    fromOther=g.surface('surface',g.skin('sk'))
    g.display('display',fromOther)
    g.capture('master',fromOther)
})
reject('another graph',()=>graph(g=>g.display('wrong',fromOther)))
const motion=parallel(
    sequence(tween('style.exposure',{from:0,to:1,duration:1,ease:'inQuad'}), hold(1),
        tween('style.exposure',{from:1,to:0,duration:1,ease:'outQuad'})),
    keyframes('actor.rightRotation',[{t:0,value:[0,2,0,0]}]),
    keyframes('surface.fluidVisible',[{t:0,value:true},{t:2,value:false}])
)
if(motion.duration!==3||motion.tracks.length!==3||Object.keys(properties).length<40)throw new Error('missing motion channels')
const first=motion.tracks[0]!.keys
if(first.length!==4||first[0]!.ease!=='inQuad'||first[1]!.ease!=='step'||first[2]!.t!==2)
    throw new Error('sequence incorrectly flattened')
if(JSON.stringify(motion.tracks[1]!.keys[0]!.value)!=='[0,1,0,0]')throw new Error('quaternion not normalized')
if(motion.tracks[2]!.keys[0]!.ease!=='step')throw new Error('boolean stepping')
export default validate({...original,nodes,tracks:[...motion.tracks]})

import {fingerWindows,palmOrientation,placePalm} from '../../authoring/motionlib/palms.js'
for(const [along,normal,expected] of [
    [[0,1,0],[0,0,-1],[0,0,0,1]],
    [[0,-1,0],[0,0,1],[1,0,0,0]],
    [[0,1,0],[0,0,1],[0,1,0,0]],
    [[0,-1,0],[0,0,-1],[0,0,1,0]],
    [[1,0,0],[.1,1,0],[.5,.5,-.5,.5]]
] as const){
    const q=palmOrientation(along,normal)
    if(Math.abs(q.reduce((sum,x,i)=>sum+x*expected[i]!,0))<.9999999)throw new Error('Wrong palm basis')
}
reject('independent',()=>palmOrientation([1,0,0],[2,0,0]))
reject('nonzero',()=>palmOrientation([0,0,0],[0,1,0]))
const palmLanes=placePalm('right',[{t:0,at:[.1,.86,.45],along:[1,0,0],normal:[0,1,0],grip:.08,reach:.45}])
if(palmLanes.tracks.length!==5||!palmLanes.tracks.some(x=>x.target==='actor.rightRotationWeight'&&x.keys[0]!.value===.45))
    throw new Error('Default wrist orientation weight not derived from reach')

const freeKey={t:0,at:[0,1,.4],along:[0,0,1],normal:[0,1,0],reach:1} as const
const freeLanes=placePalm('left',[freeKey])
if(freeLanes.tracks.length!==4||freeLanes.tracks.some(t=>t.target.endsWith('Grip')))
    throw new Error('Free grip unexpectedly consumed a lane')
if(!placePalm('left',[{...freeKey,grip:0}]).tracks.some(t=>t.target==='actor.leftGrip'&&t.keys[0]?.value===0))
    throw new Error('An explicit zero grip is significant')
reject('all palm keys',()=>placePalm('left',[freeKey,{...freeKey,t:1,grip:0}] as never))

const touch={from:.1,closed:.6,release:.9,open:1.4}
const flex=fingerWindows('right',[touch,{from:1.4,closed:1.75,release:1.75,open:2,strength:.4}])
if(flex.tracks.length!==1||flex.tracks[0]!.target!=='actor.rightFingerFit'||
   flex.tracks[0]!.keys.map(k=>k.value).join()!=='0,1,1,0,0.4,0')throw new Error('Adjacent hand contact envelopes')
reject('finger windows',()=>fingerWindows('left',[touch,{...touch,from:.9}]))
reject('finger windows',()=>fingerWindows('left',[{...touch,open:.9}]))
reject('actor.leftFingerFit',()=>fingerWindows('left',[{...touch,strength:1.01}]))
