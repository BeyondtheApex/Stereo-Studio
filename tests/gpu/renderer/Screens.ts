import {Renderer} from '../../../authoring/renderer.js'
import {compose} from '../../../authoring/standard/output.js'
import {layerColor,layerVertex} from 'studio/shaders'
const size={format:'rgba8-unorm',width:64,height:32,semantic:'display'} as const
export function project(layers:number,split=false,linear=false){
    const g=new Renderer()
    const output=g.image('projected',{...size,layers,semantic:linear?'linear':'display'})
    for(let i=0;i<(split?layers:1);++i)
        g.draw({name:'eye'+i,vertices:3,mask:split||layers===1?0:2**layers-1,
            vertex:g.bind(layerVertex,{},{offset:i}),fragment:g.bind(layerColor,{},{}),
            colors:[{view:split?g.slice(output,i,1):output}]})
    return g.plan({image:{view:output}})
}
export function monitor(inset=false,linear=false){
    const g=new Renderer()
    const source=g.externalImage('source',{...size,layers:3})
    const destination=g.image('frame',{...size,semantic:linear?'linear':'display'})
    let rejects=0
    for(const order of [[1,0],[-1],[.5],[3],[]]){
        try{compose(g,{name:'reject',source,destination,order})}catch{++rejects}
    }
    if(rejects!==5)throw Error('Invalid layer mapping admitted')
    compose(g,{name:'show',source,destination,order:[2]})
    if(inset){
        const card=g.externalImage('card',size)
        compose(g,{name:'inset',source:card,destination,load:true,
            viewport:{x:8,y:6,width:32,height:16},opacity:.5,blend:true})
    }
    return g.plan({image:{view:destination}})
}
