import {ensemble,keyframes,bake,parallel,skeleton,sequence,hold,type Motion,type ActorTarget,
        overrideTracks,bodyAnchor,box,dynamic,paint,solid,world} from '../../authoring/sdk.js'
import {rig} from '../../authoring/companion.js'

const greeting=sequence(hold(.15),parallel(
    keyframes('actor.leftHand',[{t:0,value:[0,1.3,.3]}]),
    bake('actor.leftWeight',{duration:.25,hz:30,sample:(_,u)=>u})
)) satisfies Motion<ActorTarget>

const actor={skeleton:skeleton(rig,{}),motion:greeting}
export const pair=ensemble({a:actor,b:actor},[
    {from:'$lead',to:'a',start:0,end:1},{from:'b',to:'$lead',start:1,end:2}
])
if(false){
    // @ts-expect-error Gaze links cannot point to a missing cast member
    ensemble({a:actor},[{from:'a',to:'stranger',start:0,end:1}])
    // @ts-expect-error A character program cannot take over a scene property
    ensemble({b:{...actor,motion:parallel(greeting,keyframes('light.power',[{t:0,value:3}]))}})
    // @ts-expect-error Gesture positions are vectors
    keyframes('actor.rightElbow',[{t:0,value:1}])
}

// Names, spaces and relative orientations remain typed when a module composes a scene.
import {oppose,checkDirection} from '../../authoring/direction.js'
const window={start:0,end:1}
const goal=oppose('a','left',.05)
const link={...window,actor:'$lead',hand:'right',...goal} as const
export const linked=ensemble({a:actor},[],{reaches:[link],framing:[
    {...window,pivot:goal.target,second:{actor:'a',point:'eyes'},mix:.45}
]})
if(false){
    // @ts-expect-error a typing error cannot create a new performer
    ensemble({a:actor},[],{reaches:[{...link,actor:'ghost'}]})
    // @ts-expect-error target actor must also exist
    ensemble({a:actor},[],{reaches:[{...link,...oppose('b','right',.03)}]})
    // @ts-expect-error the pelvis has no palm-local axes
    ensemble({a:actor},[],{framing:[{...window,pivot:{actor:'a',point:'pelvis',space:'palm'}}]})
    // @ts-expect-error fingers are not a wrist tracking landmark
    ensemble({a:actor},[],{framing:[{...window,focus:{actor:'a',point:'fingers'}}]})
}
const inverse={...link,actor:'a',hand:'left',...oppose('$lead','right',.05)} as const
const actors=new Set(['a','$lead'])
checkDirection({reaches:[link,{...inverse,start:1,end:2}]},actors,2)
for(const d of [{reaches:[link,link]},{reaches:[link,inverse]},{reaches:[{...link,fadeOut:1.1}]},
                {framing:[window]},{framing:[{...window,second:goal.target}]}]){
    let rejected=false
    try{checkDirection(d,actors,2)}catch{rejected=true}
    if(!rejected)throw new Error('Bad stage direction survived')
}

// A clip edit is immutable. It can add a camera channel, but the inferred
// type of the result must then keep it out of actor-only slots.
const patch=keyframes('actor.leftWeight',[{t:0,value:.68}])
const edited=overrideTracks(greeting,patch)
const take=overrideTracks(edited,keyframes('camera.distance',[{t:0,value:4}]))
const grade=oppose('a','left',.06,{stagger:[.003,0],tilt:.12})
const typed:'leftHand'=grade.target.point
if(typed!=='leftHand'||edited.duration!==greeting.duration||
   edited.tracks.length!==greeting.tracks.length||edited.tracks.at(-1)!==patch.tracks[0]||
   greeting.tracks.includes(patch.tracks[0]!))throw new Error('Track ownership changed')
let conflict=false
try{overrideTracks(greeting,patch,patch)}catch{conflict=true}
if(!conflict)throw new Error('Replacement writers conflicted')
if(false){
    // @ts-expect-error camera-edited take has retained the wide channel type
    ensemble({a:{...actor,motion:take}})
    // @ts-expect-error the eye landmark has no palm space
    ensemble({a:actor},[{from:'a',to:'$lead',start:0,end:1,space:'palm'}])
    // @ts-expect-error a palm can only include two transverse offsets
    oppose('a','right',.05,{stagger:[0,1,2]})
}

const block=box([.15,.84,.15],[.07,.06,.02],paint([.15,.5,.72]))
const props=world({
    physics:{prop:{at:[0,1,0],radius:.04,color:[1,.7,.3]}},
    objects:{pen:dynamic(block,.05),desk:solid(block),label:block}
})
const nib=bodyAnchor(props,'pen',{space:'body',offset:[0,0,.06]})
const nibId:'pen'=nib.body
void nibId
export const writing=ensemble({},[
    {from:'$lead',...nib,start:0,end:1}
],{
    reaches:[{actor:'$lead',hand:'left',target:nib,start:0,end:1}],
    framing:[{start:0,end:1,pivot:bodyAnchor(props,'desk'),focus:bodyAnchor(props,'$prop')}]
})
if(false){
    // @ts-expect-error a free mesh lacks a rigid pose
    bodyAnchor(props,'label')
    // @ts-expect-error this world has no physical hand
    bodyAnchor(props,'$hand')
    // @ts-expect-error body names are inferred from this scene
    bodyAnchor(props,'bad')
    // @ts-expect-error a body cannot use palm axes
    bodyAnchor(props,'pen',{space:'palm'})
    // @ts-expect-error a gaze cue must have exactly one target
    ensemble({a:actor},[{from:'$lead',to:'a',body:'pen',start:0,end:1}])
}

// Moving a shared trunk makes the opposite wrist and both eyes and shoulders
// dependencies of either hand. Root and sole targets stay independent.
const own=new Set(['$lead'])
for(const point of ['leftHand','leftShoulder','eyes','pelvis','leftSole'] as const){
    const self={...link,target:{actor:'$lead',point}} as const
    checkDirection({reaches:[self]},actors,2)
    let rejected=false
    try{checkDirection({reaches:[self]},actors,2,undefined,own)}catch{rejected=true}
    if(rejected!==!['pelvis','leftSole'].includes(point))throw Error('Upper-body dependency '+point)
}
const back={...inverse,target:{actor:'$lead',point:'leftShoulder'}} as const
checkDirection({reaches:[link,back]},actors,2)
let loop=false
try{checkDirection({reaches:[link,back]},actors,2,undefined,own)}catch{loop=true}
if(!loop)throw Error('Coupled return dependency accepted')
