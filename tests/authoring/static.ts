import {rig} from '../../authoring/rig.js'
import {library} from '../../authoring/sdk.js'
import {source as gestures} from '../../authoring/motionlib/gestures.js'
import {rig as other} from '../../authoring/companion.js'
import {choreography,walk} from '../../authoring/motionlib/index.js'
import {retarget} from '../../authoring/motionlib/retarget.js'
import {skeleton,graph,keyframes,tween,bake,registerMacro,useMacro,type Handle,type Value,
        type Reaction,type Output} from '../../authoring/sdk.js'

declare module '../../authoring/sdk.js' {
    interface StudioMacros { test_pan: { duration:number; center:number } }
}
registerMacro('test_pan',({duration,center})=>tween('camera.yaw',{from:center,to:center+.3,duration}))
useMacro('test_pan',{duration:.25,center:0})
const camera:Value<'camera.pivot'>=[0,1,2]
keyframes('camera.pivot',[{t:0,value:camera}])
keyframes('actor.rightRotation',[{t:0,value:[0,0,0,1]}])
keyframes('surface.fluidVisible',[{t:0,value:true,ease:'step'}])
tween('actor.rightGrip',{from:0,to:.8,duration:1})
bake('camera.fov',{duration:1,hz:30,sample:(_,u)=>20+10*u})

const animation=skeleton(rig,{
    expressions:[{target:'jawOpen',optional:true,keys:[{t:0,value:.25}]}],
    clips:[{clip:'walk',start:0,end:1,mask:['RightArm']},{clip:0,start:.7,end:2}],
    bones:[{joint:'Head',mode:'additive',keys:[{t:0,value:[0,0,0,1]}]}]
})
void animation
// Successful compilation requires every marked line to produce a diagnostic.
if(false){
    // @ts-expect-error only inspected facial shapes can be authored
    skeleton(rig,{expressions:[{target:'mouthLaugh',keys:[{t:0,value:0}]}]})
    // @ts-expect-error optional does not permit a typo in the inspected rig
    skeleton(rig,{expressions:[{target:'jawOepn',optional:true,keys:[{t:0,value:0}]}]})
    // @ts-expect-error optional channels apply to morphs only
    skeleton(rig,{fingers:[{target:'left.thumb',optional:true,keys:[{t:0,value:0}]}]})
    // @ts-expect-error a digit binds to an individual hand
    skeleton(rig,{fingers:[{target:'thumb',keys:[{t:0,value:1}]}]})
    // @ts-expect-error unknown expression in the receiving actor
    retarget(rig,other,animation,{expressions:{jawOpen:'visemeSmile'}})
    // @ts-expect-error actor-relative tracks must be additive
    skeleton(rig,{bones:[{joint:'Head',space:'actor',mode:'override',keys:[]}]})
    // @ts-expect-error no such destination bone on an inspected rig
    retarget(rig,other,animation,{joints:{Head:'MainCamera'}})
    // @ts-expect-error no such source clip
    retarget(rig,other,animation,{clips:{fly:0}})
    // @ts-expect-error role names must belong to the selected body
    choreography(rig,[walk(.5)],{roles:{head:'FaceMesh'}})
    // @ts-expect-error plants require booleans
    skeleton(rig,{locomotion:{left:[{t:0,position:[0,0,0],plant:1}]}})
    library(rig,{gestures,other},{clips:[{source:'gestures',clip:'wave',start:0,end:2,mask:['RightArm']}]})
    // @ts-expect-error a source narrows its clip names independently of the target
    library(rig,{gestures,other},{clips:[{source:'gestures',clip:'walk',start:0,end:2}]})
    // @ts-expect-error a source also narrows numeric clip indices
    library(rig,{gestures,other},{clips:[{source:'other',clip:3,start:0,end:2}]})
    // @ts-expect-error source names are derived from the motion catalog
    library(rig,{gestures},{clips:[{source:'missing',clip:0,start:0,end:2}]})
    // @ts-expect-error masks use the destination joint namespace
    library(rig,{gestures},{clips:[{source:'gestures',clip:'wave',start:0,end:2,mask:['UpperArm.R']}]})
    // @ts-expect-error the key must exist in the motion file
    library(rig,{gestures},{clips:[],sources:{gestures:{joints:{Unknown:'Head'}}}})
    // @ts-expect-error source mappings must resolve to a joint on this actor
    library(rig,{gestures},{clips:[],sources:{gestures:{joints:{Chest:'BodyMesh'}}}})
    // @ts-expect-error extraction requires an identified motion source
    library(rig,{gestures},{clips:[{clip:'run',rootMotion:'extract',start:0,end:2}]})
    // @ts-expect-error missing clip name on the inspected rig
    skeleton(rig,{clips:[{clip:'fly',start:0,end:1}]})
    // @ts-expect-error missing clip index on the inspected rig
    skeleton(rig,{clips:[{clip:2,start:0,end:1}]})
    // @ts-expect-error a descendant mask must reference a real bone
    skeleton(rig,{clips:[{clip:0,start:0,end:1,mask:['RightFin']}]})
    // @ts-expect-error unknown joint for this asset
    skeleton(rig,{bones:[{joint:'Head2',keys:[{t:0,value:[0,0,0,1]}]}]})
    // @ts-expect-error local rotations use quaternions
    skeleton(rig,{bones:[{joint:'Head',keys:[{t:0,value:[0,0,0]}]}]})
    // @ts-expect-error unknown target
    tween('camera.radius',{from:0,to:1,duration:1})
    // @ts-expect-error boolean track cannot interpolate
    tween('actor.grip',{from:false,to:true,duration:1,ease:'smooth'})
    // @ts-expect-error only four-component quaternions
    keyframes('actor.leftRotation',[{t:0,value:[1,2,3]}])
    // @ts-expect-error vec3 track cannot accept a scalar value
    keyframes('light.color',[{t:0,value:.1}])
    // @ts-expect-error booleans in a numeric channel
    keyframes('style.focus',[{t:0,value:false}])
    // @ts-expect-error literal weight out of range
    tween('actor.leftWeight',{from:0,to:1.05,duration:1})
    // @ts-expect-error bake must return the target type
    bake('camera.yaw',{duration:1,hz:30,sample:()=>[1,2,3]})
    // @ts-expect-error wrong plugin parameter type
    useMacro('test_pan',{duration:'fast',center:1})
    // @ts-expect-error unregistered macro
    useMacro('missing',{})
    graph(g=>{
        const skin=g.skin('sk')
        const shadow=g.shadow('sh',skin)
        const surface=g.surface('surface',skin,shadow)
        const post=g.grade('grade',surface)
        // @ts-expect-error requires a scene-linear surface, not a graded color
        g.capture('master',post)
        // @ts-expect-error geometry is not a valid display input
        g.display('wrong',skin)
        // @ts-expect-error geometry and shadow cannot trade places
        g.surface('wrong',shadow,skin)
        // @ts-expect-error resource handle cannot be forged
        const handle:Handle<'skin'>={id:'x'}
        return handle
    })
    // @ts-expect-error style enum admits only 0..3
    const invalidResponse:Reaction={event:'grab',action:'style',value:4}
    // @ts-expect-error unknown event name
    const invalidEvent:Reaction={event:'fake',action:'capture',value:1}
    // @ts-expect-error unsupported sensor bit depth
    const invalidBits:Output['bits']=24
    void [invalidResponse,invalidEvent,invalidBits]
}

import {fingerWindows,placePalm} from '../../authoring/motionlib/palms.js'
const press={at:[0,.93,.15],along:[0,0,1],normal:[0,1,0],t:1,reach:1,grip:.04} as const
const placed=placePalm('left',[press])
const lane:typeof placed.tracks[number]['target']='actor.leftRotation'
void lane
// @ts-expect-error a left placement must not take the other arm's channels
const otherHand:typeof placed.tracks[number]['target']='actor.rightWeight'
void otherHand
keyframes('actor.leftElbowArc',[{t:0,value:Math.PI},{t:2,value:3*Math.PI}])
if(false){
    // @ts-expect-error at least one key is required
    placePalm('right',[])
    // @ts-expect-error direction needs all three components
    placePalm('left',[{...press,normal:[0,1]}])
    // @ts-expect-error arc is an angle, not a position
    keyframes('actor.rightElbowArc',[{t:0,value:[1,0,0]}])
}

const {grip:pressed,...noGrip}=press
const placedFree=placePalm('left',[noGrip])
const gripChannel:typeof placed.tracks[number]['target']='actor.leftGrip'
// @ts-expect-error the grip lane is free, not implicitly keyed at zero
const noGripChannel:typeof placedFree.tracks[number]['target']='actor.leftGrip'
void [gripChannel,noGripChannel,pressed]
if(false){
    // @ts-expect-error a single palm pass cannot mix free and owned grip keys
    placePalm('left',[noGrip,{...press,t:2}])
}

const shape=fingerWindows('left',[{from:0,closed:.1,release:.7,open:.97}])
const fitLane:'actor.leftFingerFit'=shape.tracks[0]!.target
void fitLane
if(false){
    // @ts-expect-error windows require at least one full timing description
    fingerWindows('left',[])
    // @ts-expect-error missing open time
    fingerWindows('right',[{from:0,closed:1,release:2}])
}
