import {graph,scene,type SceneSpec,type Vec3,type HandKey} from './sdk.js'

import {loft} from '../creation/sets/loft.js'

// Grab the prop, lift it, release and press the flexible surface.
const key=(t:number,position:Vec3,grip=false):HandKey=>({t,position,grip})
const home:Vec3=[-.40,1.18,.23]
const grasp:Vec3=[-.27,1.163,.32]
const lift:Vec3=[-.14,1.383,.32]
const press:Vec3=[.11,.95,.32]

export const studio:SceneSpec={
    world:loft(),
    nodes:graph(g=>{
        const body=g.skin('body')
        const lit=g.surface('lit',body,g.shadow('shadow',body))
        const toned=g.grade('grade',g.glow('glow',lit))
        const styled=g.ink('ink',g.custom('custom',toned))
        g.display('out',g.film('film',styled))
        g.capture('master',lit)
    }),
    timeline:[
        key(0,home), key(.50,[-.27,1.26,.32]), key(.83,grasp,true), key(1.03,grasp,true),
        key(1.52,lift,true), key(1.88,lift,true), key(2.28,[.016,1.345,.32]),
        key(2.65,[-.025,1.37,.32]), key(3.30,[.08,1.21,.33]),
        key(3.65,press), key(3.92,press), key(4.40,[.08,1.21,.33]),
        key(5.20,[-.10,1.28,.33]), key(6.55,[-.32,1.24,.26]), key(7.45,home),key(8,home)
    ],
    duration:8,
    on:[{event:'grab',action:'pulse',value:.4}],
    output:{exr:true,dng:true,preview:true,exposureEV:0,bits:12,blackLevel:64,
        cfa:'RGGB',gain:[1,1,1],readNoise:0},
    history:.12,customStrength:1
}
export default scene(studio)
