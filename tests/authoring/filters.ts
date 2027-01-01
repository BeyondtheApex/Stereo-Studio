import {scene,graph,type Handle,shading,animate,raster} from '../../authoring/sdk.js'
import {film,score} from '../../creation/late-train.js'
import {selectLight,tintLight,blurMask,eyeField,unpackField,blendLight} from './programs.js'

export const program=shading({power:animate(.65,{t:1,value:.35})},u=>({
    filters:{
        select:raster(selectLight,{},2),
        tint:raster(tintLight,{power:u.power}),
        blur:raster(blurMask,{},2),
        eyeField:raster(eyeField,{},4),
        unpack:raster(unpackField,{}),
        join:raster(blendLight,{})
    }
}))
export const nodes=graph(g=>{
    const skin=g.skin('skin')
    const light=g.surface('surface',skin,g.shadow('shadow',skin))
    const p=program.filters
    const a=g.filter('a',p.select,light)
    const b=g.filter('b',p.blur,a)
    const c=g.filter('c',p.blur,b)
    const tinted=g.filter('tinted',p.tint,light,c)
    const result=g.filter('mix',p.join,light,tinted,c)
    if(false){
        // @ts-expect-error no such pass
        void p.unknown
        // @ts-expect-error a mask cannot be exposed
        g.capture('bad',c)
        // @ts-expect-error a display transformation cannot feed a lighting pass
        g.filter('source',p.select,g.film('film',light))
        // @ts-expect-error masks and linear inputs are ordered
        g.filter('wrong',p.tint,c,light)
        // @ts-expect-error explicit arity is required
        g.filter('missing',p.join,light,tinted)
        const small=g.filter('small',{...p.tint,divisor:2} as const,light,c)
        // @ts-expect-error a reduced RGB image must first be resolved to full size
        g.display('bad',small)
        // @ts-expect-error the same rule applies to the linear photo
        g.capture('bad',small)
        g.filter('expand',p.tint,small,c)
        const test:Handle<'mask'>=a
        void test
    }
    g.display('display',g.grade('grade',result))
    g.capture('photo',light)
})
export default scene({...film,nodes,shading:program,skeleton:score.skeleton})
