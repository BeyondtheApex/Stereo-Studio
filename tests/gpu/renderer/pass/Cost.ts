// Fixed scenes for the ABI microbenchmarks. One logical stereo stage
// deliberately splits into separate physical inputs and instances.
import {Renderer,type View} from 'studio/renderer'
import {filterImage} from 'studio/shaders'
import {apply} from './filters/index.js'
import {settings} from './settings.js'

function graph(count:number,mode:'prism'|'pigment'|'off',seed:number){
    const g=new Renderer()
    const shape={width:64,height:32,format:'rgba8-unorm',semantic:'linear'} as const
    const outputs:Record<string,{view:View;readback:boolean}>={}
    const views=Array.from({length:count},(_,eye)=>{
        const id=String.fromCharCode(65+eye)
        const initial=Array.from({length:shape.width*shape.height},(_,i)=>
            (0xff010203+eye*65536+i*17+seed)>>>0)
        const source=g.image('source'+id,{...shape,initial})
        const guide=g.buffer('guide'+id,4,[11+eye*7+seed])
        const target=g.image('target'+id,shape)
        const counters=g.buffer('counters'+id,16)
        outputs['image'+id]={view:target,readback:true}
        outputs['stats'+id]={view:counters,readback:true}
        return {id,source,guide,target,counters}
    })
    if(mode==='off'){
        for(const {id,source,guide,target,counters} of views){
            const temporal=g.buffer('history'+id,4,[0])
            const entry=g.bind(filterImage,{source,guide,target,counters,temporal},{strength:7,ordinal:1,reset:1})
            g.dispatch('shade'+id,entry,[8,4,1])
        }
    }else if(count===2)apply(g,'stereo',{mode,views,batchWidth:1})
    else for(const view of views)apply(g,'shade'+view.id,{mode,views:[view],batchWidth:1})
    return g.plan(outputs)
}

export default graph(settings.count,settings.mode,settings.seed)
