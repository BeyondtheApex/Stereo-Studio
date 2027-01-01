import {scene,parallel,asset,dolly,performance,montage,type HandClip,recording,schedule,rotary} from '../../authoring/sdk.js'
import live from './controller-object.js'

const device=asset('device',text=>recording(text))
const gesture=asset('gesture',text=>recording(text))
const variant=asset('variant',text=>text.trim())
const xr={take:device,fromSeconds:0,untilSeconds:.24,atSeconds:0}
const wave={take:gesture,fromSeconds:2.4,untilSeconds:2.64,atSeconds:0}
const cues=schedule({
    ...live.sequence,
    markers:[{at:.08,name:'first'},{at:.195,name:'second'}],
    photoHz:24,shutter:rotary(30,180,4,'triangle')
})
const both=performance(cues,{left:[xr],right:[xr]})
const left=performance(both,{left:[wave]})
const right=performance(left,{right:[wave]})
const split=performance(left,{right:[
    {...xr,untilSeconds:.05,speed:.5},
    {...xr,untilSeconds:.05,atSeconds:16/120}
]})

function check(test:boolean,message:string){if(!test)throw new Error(message)}
function reject(cut:HandClip[],cause:string){
    try{montage('right',cut)}catch(e){
        if(e instanceof Error&&e.message.includes(cause))return
        throw e
    }
    throw new Error('Accepted '+cause)
}
reject([{...xr,fromSeconds:-1}],'outside')
reject([{...xr,untilSeconds:1}],'outside')
reject([{...xr,speed:0}],'span or speed')
reject([{...xr,speed:Infinity}],'span or speed')
reject([xr,{...xr,atSeconds:.23}],'Overlapping')
reject([{...xr,take:{...device,right:{...device.right,sampling:'linear'}}}],'hold')
reject([{...xr,take:{...device,right:{ownership:[{at:0,until:1,owner:'controller'}]}}}],'recorded inputs')
reject([{...xr,take:{...device,right:{ownership:[{at:.02,until:1,owner:'timeline'}]}}}],'Gap')
reject([{...xr,take:{...device,right:{...device.right,replay:device.right.replay!.slice(3)}}}],'No pose')
reject([{...xr,speed:1e10}],'too short')
reject([{...xr,speed:1e7}],'collide')
reject([{...xr,speed:1e-5}],'outside')
reject([{...xr,take:{...device,right:{...device.right,replay:[
    {...device.right.replay![0]!,recordedAt:-1}
]}}}],'recorded input time')
const key=device.right.replay![0]!
const recovery=schedule({
    ownership:[
        {at:0,until:.1,owner:'replay'},
        {at:.1,until:.2,owner:'unavailable'},
        {at:.2,until:.24,owner:'replay'}
    ],
    replay:[
        {...key,at:0,grip:true},
        {...key,at:.2,grip:true},
        {...key,at:.21,grip:false},
        {...key,at:.22,grip:true}
    ]
})
const recovered=montage('right',[{...xr,entryGrip:'asRecorded',take:{...device,right:recovery}}])
check(recovered.replay!.map(k=>Number(k.grip)).join('')==='1001','recovery repeated initial override')
check(recovered.ownership![1]!.owner==='unavailable','lost track-absence interval')
const held={...xr,fromSeconds:.012,untilSeconds:.10,atSeconds:.5,speed:2}
const trim=montage('right',[held,{...xr,atSeconds:1}])
check(trim.replay![0]!.at===.5&&!trim.replay![0]!.grip,'held squeeze caused regrab')
const prior=device.right.replay!.filter(p=>p.at<=.012).at(-1)!
check(trim.replay![0]!.recordedAt===(prior.recordedAt??prior.at),'trim discarded source timestamp')
check(trim.replay!.some(k=>k.at<1&&k.grip),'armed squeeze failed after release')
check(trim.ownership!.some(l=>l.at===.544&&l.until===1&&l.owner==='unavailable'),'unsafe gap')
check(montage('right',[{...held,entryGrip:'asRecorded'}]).replay![0]!.grip,'explicit squeeze dropped')
check(left.replay===both.replay&&right.left===left.left,'other hand changed')
check(right.shutter===cues.shutter&&right.markers===cues.markers&&right.pulses===cues.pulses,'cue changed')
const chosen=variant==='device'?both:variant==='left'?left:variant==='right'?right:variant==='split'?split:undefined
if(!chosen)throw new Error('Expected device, left, right or split')
const camera=dolly([
    {t:0,at:[.31,1.13,.43],yaw:-.13,pitch:.1,distance:2.15,fov:34},
    {t:.26,at:[.35,1.11,.46],yaw:-.09,pitch:.09,distance:2.08,fov:33}
])
const motion=parallel({duration:live.duration,tracks:live.tracks??[]},camera)
export default scene({...live,motion,sequence:chosen})
