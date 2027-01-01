import {graph,keyframes,overrideTracks,validate,dolly,pointSpread,type LensPrecision,type LensTap,
        animate,withFilters,schedule,shutter} from '../authoring/sdk.js'
import {armillary} from './styles/armillary.js'
import {contactShadows} from './styles/contact-light.js'
import orrery from './orrery.js'

// Five stereo plates follow a line of brass from the lifting hand into
// the highlight. The physical performance and material coordinates stay
// shared with Orrery. Only the camera, light, exposure and sensor change.
export const engraver=armillary({
    power:animate(.26,{t:1.45,value:.45},{t:1.82,value:.81},
        {t:2.05,value:1.47},{t:2.32,value:.65},{t:2.6,value:.34})
})
// Camera-only point spread. A flat field has unit response. The extra
// horizontal lobes soften the high-contrast wires before Bayer sampling.
const glass:LensTap[]=[[0,0,112]]
for(const i of [-1,1])glass.push([i,0,4],[0,i,2],[i*2,0,1],[i*4,0,1])
// A small cool fill rides just above the brass grid. Local coordinates
// follow the rigid ball, so the nearest fingers see the reflection move.
if(!orrery.world?.lights)throw new Error('Missing Orrery light rig')
const rig=orrery.world.lights
const world={...orrery.world,lights:{...rig,points:[...rig.points,
    {body:'$prop',at:[-.03,.028,.062],rgb:[.19,.71,1],radius:.023,power:.00079} as const]}}
const motion=overrideTracks({duration:orrery.duration,tracks:orrery.tracks??[]},
    dolly([
        {t:0,at:[-.27,1.10,.32],yaw:.26,pitch:.12,distance:1.02,fov:28},
        {t:1.26,at:[-.20,1.22,.32],yaw:.24,pitch:.081,distance:.619,fov:27.5},
        {t:1.82,at:[-.19,1.25,.32],yaw:.018,pitch:.04,distance:.536,fov:23.5},
        {t:2.28,at:[-.142,1.28,.34],yaw:-.178,pitch:.037,distance:.524,fov:22.5},
        {t:2.66,at:[-.157,1.25,.34],yaw:-.343,pitch:.081,distance:.672,fov:25.5},
        {t:3.5,at:[.131,1.30,.35],yaw:.39,pitch:.105,distance:1.7,fov:31},
        {t:6.35,at:[.124,1.304,.30],yaw:.458,pitch:.161,distance:1.89,fov:31}
    ]),
    keyframes('camera.ipd',[{t:0,value:.024},{t:1.4,value:.016},{t:2.7,value:.016},{t:3.6,value:.046}]),
    keyframes('light.direction',[{t:0,value:[-.62,.77,.54]},{t:1.54,value:[-.52,.85,.46]},
        {t:2.05,value:[.13,.74,.74]},{t:2.57,value:[.63,.73,.44]}]),
    keyframes('light.power',[{t:0,value:1.42},{t:1.83,value:1.61},{t:2.05,value:2.12},{t:2.47,value:1.40}]),
    keyframes('style.glow',[{t:0,value:.079}]),
    keyframes('style.blur',[{t:0,value:2.7},{t:2.47,value:3.14}])
)
// Make room above the knuckles at closest focus, without touching the hand targets.
const framing=orrery.cast?.direction?.framing
if(!orrery.cast||!framing?.length)throw new Error('Missing Orrery follow shot')
const cast={...orrery.cast,direction:{...orrery.cast.direction,framing:framing.map((shot,i)=>
    i===0?{...shot,pivot:{body:'$prop',space:'world' as const,offset:[0,.03,.017] as const}}:shot)}}
const plates=[
    {name:'raise',at:1.5},{name:'latitude',at:1.8},{name:'flare',at:2.05},
    {name:'index',at:2.25},{name:'turn',at:2.55}
].map(mark=>({...mark,capture:true}))
const exposure=shutter({openSeconds:-.0125,closeSeconds:.0125,samples:9},
    phase=>.18+Math.sin(Math.PI*phase)**4)

export function photograph(precision:LensPrecision='nearestEven'){
    const lens=withFilters(engraver,{glass:pointSpread(glass,precision)})
    return validate({...orrery,cast,world,shading:lens,tracks:[...motion.tracks],
        nodes:graph(g=>{
            const body=g.skin('watchmaker')
            const day=g.surface('set',body,g.shadow('window',body))
            const work=contactShadows(g,day,lens.filters)
            g.display('screen',g.film('film',g.custom('stock',g.grade('grade',g.glow('glow',work)))))
            g.capture('plate',g.filter('lens',lens.filters.glass,work))
        }),
        output:{exr:true,dng:true,preview:true,exposureEV:-.75,bits:14,blackLevel:512,
            cfa:'GRBG',gain:[1.04,1,.98],readNoise:.74},
        sequence:schedule({...orrery.sequence,shutter:exposure,
            markers:[...orrery.sequence?.markers??[],...plates].sort((a,b)=>a.at-b.at),
            sensor:{iso:100,exposureSeconds:.025,fNumber:5.6,focalLengthMm:60,seed:621,
                response:[.82,.15,.03,.062,.86,.078,.016,.132,.852],
                fullWellElectrons:56800,shotNoise:true}
        })
    })
}
export default photograph()
