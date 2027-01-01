import {Renderer} from '../../../authoring/renderer.js'

export const pixel={width:1,height:1,format:'rgba8-unorm',semantic:'linear'} as const
export function texel(i:number,version:number){
    return (0xff000000|((i*29+123*version)&255)|(((251-i+version)&255)<<8)|(((i*7+9+version)&255)<<16))>>>0
}
export function source(version:number){
    const g=new Renderer()
    const outputs:Record<string,{view:ReturnType<Renderer['image']>}>={}
    for(let i=0;i<64;i++){
        const name='live.'+i
        const view=g.image(name,pixel)
        g.copy(name,g.image('upload.'+i,{...pixel,initial:[texel(i,version)]}),view)
        outputs[name]={view}
    }
    return g.plan(outputs)
}
