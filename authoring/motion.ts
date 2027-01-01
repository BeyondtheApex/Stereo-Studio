import {scene,sequence,parallel,tween,keyframes,bake,hold,registerMacro,useMacro} from './sdk.js'
import {studio} from './studio.js'

// Declaration merging lets project modules contribute typed authoring macros.
// All macro code runs now, never inside the player.
declare module './sdk.js' {
    interface StudioMacros {
        orbit:{duration:number;start:number;peak:number}
    }
}
registerMacro('orbit',({duration,start,peak})=>sequence(
    tween('camera.yaw',{from:start,to:peak,duration:duration*.5,ease:'inOutCubic'}),
    tween('camera.yaw',{from:peak,to:start,duration:duration*.5,ease:'inOutCubic'})
))
const motion=parallel(
    useMacro('orbit',{duration:8,start:-.13,peak:.22}),
    keyframes('camera.pivot',[
        {t:0,value:[-.04,1.285,.04],ease:'smooth'},
        {t:1.6,value:[-.11,1.34,.13],ease:'outQuad'},
        {t:3.75,value:[.005,1.226,.12],ease:'inOutCubic'},
        {t:8,value:[-.04,1.285,.04]}
    ]),
    sequence(
        tween('camera.distance',{duration:2,from:2.15,to:1.82,ease:'smooth'}),
        hold(2),
        tween('camera.distance',{duration:4,from:1.82,to:2.15,ease:'inQuad'})
    ),
    keyframes('light.color',[
        {t:0,value:[1,.892,.785]}, {t:2,value:[1,.74,.54]},
        {t:4,value:[.73,.87,1]}, {t:8,value:[1,.892,.785]}
    ]),
    keyframes('material.roughness',[{t:0,value:1},{t:4,value:.77},{t:8,value:1}]),
    keyframes('actor.lookWeight',[{t:0,value:.46},{t:1.5,value:.78},{t:5,value:.54},{t:8,value:.46}]),
    bake('actor.lookAt',{duration:8,hz:6,sample:(_,u)=>[
        -.14-.17*Math.cos(2*Math.PI*u),1.16+.17*Math.sin(2*Math.PI*u),.38
    ]}),
    keyframes('style.glow',[{t:0,value:.08},{t:1.7,value:.28},{t:3,value:.08},{t:8,value:.08}]),
    keyframes('capture.exposureEV',[{t:0,value:0},{t:4,value:.35},{t:8,value:0}])
)
export default scene({...studio,motion})
