import {animate,shading,bind,raster,scene} from '../../authoring/sdk.js'
import {mixFinish,showHands,selectLight} from './programs.js'
import {film,score} from '../../creation/late-train.js'

const hue=animate([.9,.74,.56],{t:2,value:[.8,.9,1]})
const look=shading({hue,strength:.46},u=>({
    finish:bind(mixFinish,{hue:u.hue,strength:u.strength})
}))
if(false){
    // @ts-expect-error A scalar cannot become a vector.
    animate(.25,{t:2,value:[1,0,0]})
    // @ts-expect-error All values use the initial vector's width.
    animate([0,1],{t:2,value:[1,2,3]})
    shading({hue,strength:.37},u=>{
        // @ts-expect-error Unknown parameter name.
        void u.typo
        // @ts-expect-error A scalar slot cannot feed a float3 argument.
        bind(mixFinish,{hue:u.strength,strength:.7})
        // @ts-expect-error A scalar constant cannot feed a float3 argument.
        bind(mixFinish,{hue:.8,strength:u.strength})
        // @ts-expect-error Required named argument missing.
        bind(mixFinish,{hue:u.hue})
        // @ts-expect-error An entry with no parameters rejects extra bindings.
        bind(showHands,{unknown:.2})
        // @ts-expect-error A fullscreen shader cannot be used as a surface.
        bind(selectLight,{})
        // @ts-expect-error A finish stage cannot be used as a raster filter.
        raster(mixFinish,{hue:u.hue,strength:u.strength})
        // @ts-expect-error Parameters cannot contain source text.
        bind(mixFinish,{hue:u.hue,strength:'0.2'})
        return {surface:bind(showHands,{})}
    })
    // @ts-expect-error A finish entry does not have a surface-stage signature.
    shading({},()=>({surface:bind(mixFinish,{hue:[1,2,3],strength:.2})}))
}
export default scene({...film,skeleton:score.skeleton,shading:look})
