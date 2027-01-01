import {placePalm,type PalmKey} from '../authoring/motionlib/palms.js'
import {bake,graph,keyframes,parallel,scene,dolly} from '../authoring/sdk.js'
import {rig} from '../authoring/rig.js'
import {choreography,sit,stand,still,turn,walk} from '../authoring/motionlib/index.js'
import {station} from './sets/platform.js'

// A traveller sits down just as an approaching light catches her attention.
export const score=choreography(rig,[
    still(.35),walk(1.20),turn(Math.PI/2),still(.17),sit(1.45,{height:.44}),
    still(2.15),stand(1.24),still(.38),walk(1.45,{stepTime:.43}),still(.51)
])
const moment=(i:number)=>score.sections[i]!.start
const seat=moment(5),rise=moment(6),depart=moment(8)
// Ease each palm onto a separate contact patch. The directions follow
// the slope of the upper leg, with slightly different timing on each side.
function rest(side:'left'|'right'){
    const right=side==='right'
    const z=right?.217:-.026
    const touch=right?.6343:.6336
    const fold=right?.323:.252
    const target=(t:number,x:number,y:number,reach:number,grip:number,turn=reach):PalmKey=>({
        t,at:[x,y,z],reach,turn,grip,
        along:[1,-.41,right?-.062:.066],normal:[.41,1,right?-.064:.064]
    })
    const settle=seat+(right?.18:.24),release=rise-(right?.78:.39)
    return placePalm(side,[
        target(0,-1.405,.677,0,right?.14:.08),
        target(seat-(right?.46:.38),-1.405,.677,0,.08),
        target(settle,-1.405,touch,1,fold),
        target(release,-1.405,touch,1,fold),
        target(release+.26,-1.35,.695,.91,.09,.71),
        target(rise+(right?.14:.28),-1.29,.735,0,right?.18:.13),
        target(depart,-1.29,.735,0,right?.105:.09)
    ])
}
export const film={
    world:station(),duration:score.duration,
    timeline:[{t:0,position:[0,0,0] as const,grip:false}],
    nodes:graph(g=>{
        const skin=g.skin('costume')
        const scene=g.surface('daylight',skin,g.shadow('sun',skin))
        g.display('screen',g.film('print',g.custom('afterglow',g.grade('warm',g.glow('sunset',scene)))))
        g.capture('negative',scene)
    }),
    on:[],history:.11,customStrength:.68,
    output:{exr:true,preview:true,dng:true,exposureEV:-.25,bits:14 as const,blackLevel:256,
        cfa:'GBRG' as const,gain:[.96,1,.88] as const,readNoise:1},
    motion:parallel(
        rest('right'),rest('left'),
        keyframes('actor.feet',[{t:0,value:[-1.35,0,-1.10]}]),
        keyframes('actor.lookAt',[
            {t:0,value:[-1,1.24,.33]},{t:3.15,value:[-1.64,.46,.13]},
            {t:seat,value:[.2,.84,.35]},{t:rise-.90,value:[.2,.84,.35]},
            {t:rise-.42,value:[1.85,1.6,1.24]},{t:depart,value:[2.7,1.4,.25]}
        ]),
        keyframes('actor.lookWeight',[{t:0,value:.31},{t:seat,value:.52},{t:rise-.41,value:.91},{t:depart,value:.42}]),
        keyframes('light.direction',[{t:0,value:[.56,.53,.68]}]),
        keyframes('light.color',[{t:0,value:[1,.791,.61]}]),
        keyframes('light.power',[{t:0,value:2.46}]),
        keyframes('light.sky',[{t:0,value:[.47,.62,.78]}]),
        keyframes('light.ambient',[{t:0,value:.56}]),
        keyframes('light.rim',[{t:0,value:.91}]),
        bake('style.exposure',{duration:score.duration,hz:15,sample:t=>-.24+.32*Math.exp(-(((t-rise+.44)/.46)**2))}),
        keyframes('style.glow',[{t:0,value:.125}]),
        keyframes('style.grain',[{t:0,value:.006}]),
        keyframes('style.blur',[{t:0,value:2.4},{t:seat+1.35,value:4.6},{t:depart,value:1.9}]),
        dolly([
            {t:0,at:[-1.47,.879,-.95],yaw:.51,pitch:.073,distance:3.63,fov:36.8},
            {t:2.65,at:[-1.41,.885,.09],yaw:.36,pitch:.104,distance:3.37,fov:37.8},
            {t:4.1,at:[-1.49,.89,.08],yaw:.315,pitch:.072,distance:3.26,fov:36.5},
            {t:seat,at:[-1.58,.704,.10],yaw:.475,pitch:.121,distance:2.96,fov:35},
            {t:rise-.43,at:[-1.51,1.092,.10],yaw:.675,pitch:.025,distance:1.64,fov:31},
            {t:depart-.08,at:[-1.31,.868,.09],yaw:.32,pitch:.073,distance:3.43,fov:36.5},
            {t:score.duration,at:[-.12,.872,.06],yaw:.048,pitch:.062,distance:3.64,fov:35.5}
        ])
    )
}
export default scene({...film,skeleton:score.skeleton})
