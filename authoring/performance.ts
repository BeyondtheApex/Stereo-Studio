import {axisAngle,keyframes,parallel,scene,skeleton} from './sdk.js'
import {studio} from './studio.js'
import {rig} from './rig.js'

// Native clip sampling with masked, overlapping upper-body gestures. The legs
// keep their stance. A procedural hand IK target still has the final say.
const upper=['Spine02'] as const
const acting=skeleton(rig,{
    clips:[
        {clip:'walk',start:.2,end:3.4,offset:.17,speed:.51,loop:true,weight:.45,fadeIn:.65,fadeOut:.85,mask:upper},
        {clip:0,start:2.55,end:4.8,offset:.26,speed:.47,loop:true,weight:.28,fadeIn:.85,fadeOut:.60,mask:upper},
        {clip:'walk',start:4.2,end:7.8,offset:.71,speed:-.56,loop:true,weight:.26,fadeIn:.65,fadeOut:.8,mode:'additive',mask:['LeftArm']}
    ],
    bones:[
        {joint:'Head',mode:'additive',weight:.8,keys:[
            {t:0,value:axisAngle([0,1,0],0)},
            {t:.82,value:axisAngle([1,.7,0],.25),ease:'inOutCubic'},
            {t:1.68,value:axisAngle([1,0,0],.045)},
            {t:3.52,value:axisAngle([1,-.62,0],.34)},
            {t:6,value:axisAngle([0,1,0],-.12)},
            {t:8,value:axisAngle([0,1,0],0)}
        ]},
        {joint:'Spine01',mode:'additive',keys:[
            {t:0,value:[0,0,0,1]}, {t:.92,value:axisAngle([1,.2,0],.075)},
            {t:2,value:[0,0,0,1]}, {t:3.72,value:axisAngle([1,-.4,0],.13)},
            {t:5,value:[0,0,0,1]}
        ]}
    ]
})
export default scene({...studio,skeleton:acting,motion:parallel(
    keyframes('camera.distance',[{t:0,value:2.18},{t:2,value:1.88},{t:8,value:2.18}]),
    keyframes('actor.lookWeight',[{t:0,value:.14},{t:1.5,value:.25},{t:8,value:.14}])
)})
