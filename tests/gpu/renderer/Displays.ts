import {Renderer} from '../../../authoring/renderer.js'
import {compose} from '../../../authoring/standard/output.js'
import {session,type Pipeline} from '../../../authoring/session.js'
import {predictedEye,observeEye} from 'studio/shaders'
import {apply} from './pass/filters/index.js'
type Filter='pigment'|'prism'|'relay'
const options={format:'rgba8-unorm',width:160,height:96,layers:3,semantic:'display'} as const
function live(mode?:Filter){
    const g=new Renderer()
    const observations=g.externalBuffer('observations',48)
    const color=g.image('array',options)
    g.draw({name:'observations',vertex:g.bind(predictedEye,{observations},{}),mask:7,
        fragment:g.bind(observeEye,{},{}),vertices:3,colors:[{view:color}]})
    if(!mode)return g.plan({color:{view:color},reference:{view:color,readback:true}})
    const result=g.image('filtered',options)
    // The host can bind individual layers directly. Independent queue
    // batches need exclusive ownership, so expose the copies in the graph.
    const queue=mode!=='pigment'
    const plane={...options,layers:1}
    // A 17-code step cancels the simulated eye separation at some poses.
    const views=['A','B','C'].map((id,i)=>{
        const input=g.slice(color,i,1)
        const source=queue?g.image('source'+id,plane):input
        if(queue)g.copy('extract'+id,input,source)
        return {id,source,guide:g.buffer('guide'+id,4,[11+64*i]),
            target:queue?g.image('target'+id,plane):g.slice(result,i,1),
            counters:g.buffer('count'+id,16)}
    })
    apply(g,'temporal',{mode,views})
    if(queue)views.forEach(({target,id},i)=>g.copy('place'+id,target,g.slice(result,i,1)))
    return g.plan({color:{view:result},reference:{view:result,readback:true},
        raw:{view:color,readback:true},a:{view:views[0]!.counters,readback:true},
        b:{view:views[1]!.counters,readback:true},c:{view:views[2]!.counters,readback:true}})
}
function screen(name:string,order:number[],linear=false):Pipeline{
    const g=new Renderer()
    const source=g.externalImage('array',options)
    const destination=g.image('color',{...options,layers:order.length,semantic:linear?'linear':'display'})
    compose(g,{name,source,destination,order})
    return {name,trigger:'display',graph:g.plan({image:{view:destination}}),
        links:[{input:'array',producer:'camera',output:'color',selection:'current'}]}
}
export function screens(srgb:boolean,mode?:Filter){
    return session([screen('desktop',[2]),screen('auxiliary',[0]),
        screen('projection',[1,0],srgb),{name:'camera',trigger:'display',graph:live(mode)}])
}
export default screens(false)
