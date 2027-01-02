import {Renderer,type View} from 'studio/renderer'
import {filterImage,screen,scene,compose} from 'studio/shaders'
import {apply,type FilterMode} from './filters/index.js'
import {settings} from './settings.js'

interface Options {
  suite?:boolean
  queueFault?:{sequence:number;behavior:1|2|3|4|5};layers:number;stages:readonly (FilterMode|'control')[]
  width?:number;height?:number;reverse?:boolean;separate?:boolean;publish?:boolean;batchWidth?:1|2;interrupt?:{sequence:number;eye:number}
}

export function build(options:Options){
  const {layers,width=32,height=16,reverse=false,stages}=options
  const g=new Renderer()
  const shape={width,height,layers,format:'rgba8-unorm',semantic:'linear'} as const
  const source=options.separate?undefined:g.image('unfiltered',shape)
  const vertex=g.bind(screen,{},{})
  if(source)g.draw({name:'scene',vertex,fragment:g.bind(scene,{},{}),vertices:3,mask:layers===1?0:(1<<layers)-1,
    colors:[{view:source}]})
  const views=Array.from({length:layers},(_,eye)=>{
    const id=String.fromCharCode(65+eye)
    const layer=reverse?layers-1-eye:eye
    const input=source?g.slice(source,layer,1):g.image('source'+id,{...shape,layers:1})
    if(!source)g.draw({name:'scene'+id,vertex,fragment:g.bind(scene,{},{}),vertices:3,colors:[{view:input}]})
    return {id,layer,source:input,guide:g.buffer('key'+id,4,[11+eye*17]),
      counters:g.buffer('fixed'+id,16,[width*height,11+eye*17,0,11+eye*17])}
  })
  for(const [index,mode] of stages.entries()){
    const name='color'+index
    const filtered=options.separate?undefined:g.image('pass'+index,{...shape,layers:mode==='common'?1:layers})
    const inputs=(mode==='common'?views.slice(0,1):views).map((v,eye)=>({
      ...v,
      // Each external queue must own disjoint resources.
      guide:mode==='echo'?g.buffer('key'+index+v.id,4,[11+eye*17]):v.guide,
      target:!filtered?g.image('out'+index+v.id,{...shape,layers:1})
        :g.slice(filtered,mode==='common'?0:v.layer,1),
      counters:g.buffer('counts'+index+v.id,16)
    }))
    if(mode==='control'){
      for(const {id,source,guide,target,counters} of inputs){
        const temporal=g.buffer('history'+index+id,4,[0])
        const entry=g.bind(filterImage,{source,guide,target,counters,temporal},{strength:7,ordinal:1,reset:1})
        g.dispatch(name+id,entry,[Math.ceil(width/8),Math.ceil(height/8),1])
      }
    }else if(mode==='common'){
      const {source,guide,target,counters}=inputs[0]!
      apply(g,name,{mode,input:{source,guide,target,counters}})
    }else{
      apply(g,name,{mode,views:inputs,suite:options.suite,batchWidth:options.batchWidth,interrupt:options.interrupt,queueFault:options.queueFault})
    }
    for(const [i,v] of views.entries()){
      const entry=inputs[mode==='common'?0:i]!
      v.source=entry.target
      v.counters=entry.counters
    }
  }
  const result=g.image('resolved',shape)
  const outputs:Record<string,{view:View;readback:boolean}>={}
  for(const {id,source:filtered,counters:stats,layer} of views){
    const view=g.slice(result,layer,1)
    g.draw({name:'compose'+id,vertex,fragment:g.bind(compose,{filtered,stats},{}),vertices:3,colors:[{view}]})
    outputs['image'+id]={view,readback:true}
    outputs['stats'+id]={view:stats,readback:true}
    if(options.publish&&id==='A'){
      outputs['shared']={view,readback:false}
      outputs['sum']={view:stats,readback:false}
      if(stages.includes('prism')||stages.includes('relay'))outputs['intermediate']={view:filtered,readback:false}
    }
  }
  return g.plan(outputs)
}
export default build(settings)
