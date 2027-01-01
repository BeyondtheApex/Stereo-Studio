import {axisAngle,ensemble,scene,bodyAnchor,box,dynamic,paint,solid,sphere,world,schedule} from '../../authoring/sdk.js'
import {studio} from '../../authoring/studio.js'

const blue=paint([.025,.26,.418],.24)
const gold=paint([.95,.61,.18],.16,'metal')
const pointer=sphere([.054,.038,-.035],.014,gold)
const wheel=dynamic(box([.248,1.281,.368],[.16,.036,.05],blue),.16,false)
const stand=solid(box([.086,1.22,.317],[.025,.05,.01],gold,axisAngle([0,1,0],.63)))
const set=world({objects:{lamp:sphere([.8,1.6,.7],.12,gold),stand,wheel},parts:{wheel:[pointer]},drives:[{
    body:'wheel',start:0,end:2.5,frequencyHz:5,maxForce:6,maxTorque:.085,keys:[
        {t:0,position:wheel.center,rotation:[0,0,0,1]},
        {t:.9,position:[.285,1.314,.342],rotation:axisAngle([0,1,0],1.31)},
        {t:1.45,position:[.212,1.311,.297],rotation:axisAngle([0,1,0],1.96)},
        {t:2.5,position:wheel.center,rotation:axisAngle([0,1,0],2.85)}
    ]
}]})
const tip=bodyAnchor(set,'wheel',{space:'body',offset:pointer.center})
const fixed=bodyAnchor(set,'stand',{space:'body',offset:[0,.025,.018]})
const view=bodyAnchor(set,'wheel',{offset:[0,.005,.07]})
const span={start:.62,end:1.4}
export default scene({...studio,world:set,duration:2,history:0,on:[],
    timeline:[{t:0,position:[-.38,1,.15],grip:false}],
    cast:ensemble({},[
        {from:'$lead',start:0,end:.62,...fixed},
        {from:'$lead',...span,...tip},
        {from:'$lead',start:1.4,end:2,transition:.12,...fixed}
    ],{
        reaches:[{...span,actor:'$lead',hand:'left',target:tip,rotation:axisAngle([1,0,0],1.02)}],
        framing:[{...span,pivot:tip,second:fixed,mix:.2,focus:view,convergence:tip}]
    }),
    // The cut inside physics step 60 is entirely invisible at 120 Hz.
    // A 240 Hz observer at its midpoint must still receive the solved pose.
    sequence:schedule({time:[{at:0,animation:0},{at:.5,animation:.5},
        {at:60.5/120,animation:.8},{at:61/120,animation:.5},{at:1,animation:1},
        {at:1.25,animation:1},{at:1.5,animation:1.6},{at:2.5,animation:0}]})
})
