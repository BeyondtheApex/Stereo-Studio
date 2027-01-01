// Same studio world, two identical stereo rigs and an independent camera.
// Each local graph uses the public builder and the scene's shader vocabulary.
import {studio} from '../../authoring/studio.js'
import {program as filters,nodes as filtered} from '../authoring/filters.js'
import {asset,graph,scene,type RenderPipeline,type LogicalView,type OutputPlan} from '../../authoring/sdk.js'

const variant=asset('case',s=>s.trim().replace(/^algorithm-/, ''))
const tone=graph(g=>{
    const body=g.skin('body')
    const light=g.surface('lit',body)
    g.display('out',g.monochrome('tone',light))
    g.capture('master',light)
})
const primary=studio.nodes
const stereo:LogicalView[]=['left','right'].map((name,sourceIndex)=>({name,source:'scene',sourceIndex}))
const pipeline=(name:string,views:LogicalView[]):RenderPipeline=>({
    name,views,grouping:'auto',outputs:[{name:'frame',stage:'display'}]
})
const main=pipeline('main',stereo), copy=pipeline('compare',stereo)
const tripod=pipeline('tripod',[{name:'center',source:'camera',camera:{yaw:0.47}}])
const pipelines=[main,copy,tripod]
let nodes=primary
switch(variant){
    case 'base':break
    case 'tone':nodes=tone;break
    case 'mixed':copy.nodes=tone;break
    case 'all':for(const p of pipelines)p.nodes=tone;break
    case 'second':nodes=tone;copy.nodes=primary;break
    case 'filter-none':break
    case 'filter-all':nodes=filtered;break
    case 'filter-one':copy.nodes=filtered;break
    default:throw Error('Unknown algorithm test')
}
const outputs:OutputPlan={version:1,pipelines,targets:[],bindings:[]}
for(const p of pipelines){
    outputs.targets.push({name:p.name,kind:'offscreen',format:'rgba8-unorm',color:'display-srgb',layers:p.views.length})
    for(const [targetLayer,view] of p.views.entries())outputs.bindings.push({
        pipeline:p.name,view:view.name,output:'frame',target:p.name,targetLayer,conversion:'identity'
    })
}
// Structural checks come from the generated contract, dataflow checks from
// the same graph validator used for the scene default.
if(variant==='mixed'){
    const original=copy.nodes!
    function reject(next:typeof original,reason:string){
        copy.nodes=next
        try{scene({...studio,outputs})}
        catch(e){if(String(e).includes(reason))return;throw e}
        finally{copy.nodes=original}
        throw Error('Expected rejection for '+reason)
    }
    const cycle=original.map(n=>({...n,inputs:[...n.inputs]}))
    cycle.find(n=>n.id==='tone')!.inputs=['tone']
    reject(cycle,'cycle')
    const dangling=original.map(n=>({...n,inputs:[...n.inputs]}))
    dangling.find(n=>n.id==='tone')!.inputs=['other.pipeline']
    reject(dangling,'missing node')
    reject(original.slice(0,3),'outputs')
    // @ts-expect-error Display and capture require different resource domains.
    if(false)graph(g=>g.capture('bad',g.skin('body')))
    // @ts-expect-error Operation spellings come from the TypeSpec contract.
    if(false)copy.nodes=[{id:'bad',op:'unknown-pass',inputs:[]}]
}
export default scene({...studio,nodes,outputs,...(variant.startsWith('filter-')?{shading:filters}:{})})
