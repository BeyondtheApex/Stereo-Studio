import {axisAngle,keyframes,parallel,scene,skeleton} from '../sdk.js'
import {studio} from '../studio.js'
import {rig} from '../rig.js'
import {face,blink,glance,expression,smile,speech,hand} from '../motionlib/expressions.js'

export const acting=skeleton(rig,{
    expressions:face(rig,[
        glance(.18,.63,.13,.49),
        ...blink(.82,.205),
        expression(.91,{browRaiseRight:.32,browRaiseLeft:.56},.21,.28,.43),
        smile(1.12,.52,.74),
        ...speech([
            {at:2.35,shape:'MBP',duration:.18},{at:2.48,shape:'A',duration:.28},
            {at:2.70,shape:'L',duration:.19},{at:2.84,shape:'O',duration:.31},
            {at:3.08,shape:'S',duration:.18},{at:3.27,shape:'I',duration:.22},
            {at:3.43,shape:'FV',duration:.20},{at:3.59,shape:'U',duration:.28},
            {at:3.84,shape:'E',duration:.24}
        ]),
        ...blink(3.08,.16),
        glance(4.18,-.63,-.57,.65),
        expression(4.16,{browPinch:.31,browRaiseLeft:.22}),
        ...blink(5.06,.19,.004),
        smile(5.12,.43,.67,.11)
    ]),
    fingers:[
        ...hand('right',[
            {t:0,pose:'relaxed'},{t:1.25,pose:'open'},{t:1.76,pose:'point'},
            {t:2.26,pose:'point'},{t:2.83,pose:'pinch'},{t:3.55,pose:'pinch'},
            {t:4.17,pose:'relaxed'},{t:4.52,pose:'fist'},{t:4.74,pose:'fist'},
            {t:5.16,pose:'open'},{t:5.86,pose:'relaxed'}
        ]),
        ...hand('left',[{t:0,pose:'relaxed'}])
    ],
    bones:[{joint:'Head',mode:'additive',space:'actor',keys:[
        {t:0,value:[0,0,0,1]},{t:.56,value:axisAngle([0,1,0],.077)},
        {t:1.29,value:axisAngle([0,0,1],-.055)},{t:2.47,value:axisAngle([1,0,0],.047)},
        {t:3.52,value:axisAngle([1,0,0],-.034)},
        {t:4.56,value:axisAngle([.6,-1,0],.14)},
        {t:5.76,value:[0,0,0,1]}
    ]}]
})

export const settings={
    ...studio,duration:6.8,on:[],
    timeline:[
        {t:0,position:[-.39,1.16,.19] as const,grip:false},
        {t:1.4,position:[-.244,1.412,.23] as const,grip:false},
        {t:2.6,position:[-.210,1.396,.25] as const,grip:false},
        {t:4.5,position:[-.20,1.365,.26] as const,grip:false},
        {t:5.8,position:[-.39,1.16,.19] as const,grip:false}
    ]
}

export const camera=(height:number)=>parallel(
    keyframes('actor.lookWeight',[{t:0,value:0}]),
    keyframes('actor.rightWeight',[{t:0,value:.12},{t:1.36,value:1},{t:4.8,value:1},{t:6.04,value:.12}]),
    keyframes('actor.rightRotation',[{t:0,value:[0,0,0,1]}]),
    keyframes('actor.rightRotationWeight',[{t:0,value:0},{t:1.23,value:.97},{t:4.9,value:.97},{t:5.88,value:0}]),
    keyframes('camera.pivot',[{t:0,value:[-.024,height,.08]},{t:1.7,value:[-.092,height-.047,.105]},
                           {t:4.6,value:[-.092,height-.047,.105]},{t:5.65,value:[-.024,height,.08]}]),
    keyframes('camera.yaw',[{t:0,value:0},{t:3.7,value:-.16},{t:6.3,value:.02}]),
    keyframes('camera.pitch',[{t:0,value:.015}]),
    keyframes('camera.distance',[{t:0,value:.80},{t:1.76,value:1.09},{t:4.65,value:1.09},{t:5.8,value:.79}]),
    keyframes('camera.convergence',[{t:0,value:.94}]),
    keyframes('camera.fov',[{t:0,value:33}])
)
export default scene({...settings,motion:camera(1.475),skeleton:acting})
