import {axisAngle,scene,keyframes,parallel,skeleton,dolly,schedule,gesture,stroke} from '../authoring/sdk.js'
import {rig} from '../authoring/rig.js'
import {face,blink,expression,glance,smile} from '../authoring/motionlib/expressions.js'
import {film} from './late-train.js'
import {print} from './afterlight.js'
import {station} from './sets/platform.js'

const roll=(v:number)=>axisAngle([0,0,1],v)
const echo=1.25
const right=stroke([
    gesture(.21,[-.32,.89,.14],{weight:0}),
    gesture(.51,[-.40,1.13,.32],{weight:.72}),
    gesture(.83,[-.47,1.49,.31],{rotation:roll(.28)}),
    gesture(1.04,[-.51,1.61,.25],{rotation:roll(.54)}),
    gesture(1.28,[-.35,1.65,.21],{rotation:roll(-.42)}),
    gesture(1.52,[-.53,1.60,.26],{rotation:roll(.56)}),
    gesture(1.78,[-.37,1.66,.22],{rotation:roll(-.36)}),
    gesture(2.1,[-.42,1.56,.28],{rotation:roll(.2)}),
    gesture(2.49,[-.27,1.27,.35],{grip:true,rotation:roll(-.38)}),
    gesture(2.71,[-.24,1.24,.37],{grip:true,rotation:roll(-.42)}),
    gesture(3.1,[-.26,1.28,.40],{rotation:roll(-.49)}),
    gesture(3.4,[-.43,1.02,.29],{weight:.72}),
    gesture(3.93,[-.34,.88,.16],{weight:0})
],3.94)
const left=stroke([
    gesture(echo,[.31,.96,.13],{weight:0}),
    gesture(1.72,[.32,1.14,.33],{weight:.66}),
    gesture(2.04,[.45,1.42,.28],{rotation:roll(-.15)}),
    gesture(2.32,[.32,1.31,.36],{rotation:roll(.44)}),
    gesture(2.48,[.28,1.29,.39],{grip:true,rotation:roll(.62)}),
    gesture(2.79,[.23,1.25,.38],{grip:true,rotation:roll(.38)}),
    gesture(3.13,[.23,1.34,.37],{rotation:roll(.52)}),
    gesture(3.50,[.44,1.43,.3],{rotation:roll(-.55)}),
    gesture(3.91,[.36,1.05,.2],{weight:.63}),
    gesture(4.26,[.3,.91,.12],{weight:0})
],4.27)
export default scene({
    ...film,world:station({continuousFloor:true}),samples:4,duration:4.9,
    shading:{...print,params:print.params.map(p=>({...p,keys:[p.keys[0]!]}))},
    sequence:schedule({
        ...right,left,
        markers:[{at:.38,name:'recognition'},{at:2.48,name:'answer'},{at:3.14,name:'open'}],
        pulses:[
            {on:'marker',marker:'recognition',hand:'right',amplitude:.21,seconds:.016},
            {on:'marker',marker:'answer',hand:'left',amplitude:.18,seconds:.016},
            {on:'marker',marker:'open',hand:'right',amplitude:.14,seconds:.012}
        ]
    }),
    skeleton:skeleton(rig,{expressions:face(rig,[
        glance(.02,-.56,-.02,.22),...blink(.31,.14),smile(.54,.67,1.33),
        expression(.59,{browRaiseLeft:.45,browRaiseRight:.36},.21,.38,.46),
        glance(2.05,.05,-.52,.60),...blink(2.28,.2),smile(3,.46,.94),...blink(3.91,.175)
    ])}),
    motion:parallel(
        keyframes('actor.rightWeight',[{t:0,value:0}]),
        keyframes('actor.leftWeight',[{t:0,value:0}]),
        keyframes('actor.lookWeight',[{t:0,value:.48}]),
        keyframes('actor.lookAt',[{t:0,value:[-.82,1.54,.52]},{t:.66,value:[-.21,1.65,1.36]},
            {t:2.10,value:[.03,1.51,.93]},{t:2.44,value:[.01,1.19,.39]},{t:3.19,value:[-.13,1.51,1.55]}]),
        keyframes('light.color',[{t:0,value:[1,.844,.68]}]),
        keyframes('light.power',[{t:0,value:2.22}]),
        keyframes('style.exposure',[{t:0,value:-.17}]),
        dolly([{t:0,at:[-.112,1.339,.092],yaw:.37,pitch:.005,distance:2.56,fov:32},
            {t:2.8,at:[-.022,1.37,.128],yaw:.131,pitch:.013,distance:2.14,fov:31},
            {t:4.90,at:[.027,1.32,.105],yaw:-.078,pitch:.04,distance:2.46,fov:30}])
    )
})
