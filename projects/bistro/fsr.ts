import {Renderer,type View,type PassPackage} from 'studio/renderer'

const extension:PassPackage={
    name:'fsr4',manifest:'fsr/pass.json',contract:1,configVersion:1,
    views:{mode:'single',maxBatch:1,history:true},execution:'external'
}
type Image=View<'image'>
const bits=(f:number)=>new Uint32Array(new Float32Array([f]).buffer)[0]!
export function upscale(g:Renderer,source:{color:Image,depth:Image,motion:Image,reactive:Image},
    output:{width:number,height:number},camera:{near:number,far:number,fov:number,fps:number,phases:number,sharpness:number},id="main"){
    const result=g.image('upscaled_'+id,{...output,format:'rgba16-float',semantic:'linear'})
    const sample=(view:Image)=>({view,access:'sample' as const})
    g.external({name:'fsr4_'+id,extension,config:[bits(camera.near),bits(camera.far),bits(camera.fov),
        bits(1000/camera.fps),camera.phases,bits(camera.sharpness)],
        bindings:[{id,ports:{color:sample(source.color),depth:sample(source.depth),
            motion:sample(source.motion),reactive:sample(source.reactive),result:{view:result,access:'write'}}}]})
    return result
}
