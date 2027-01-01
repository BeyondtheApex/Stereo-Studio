import type {LogicalView,MaterialPlane,OutputPlan,PipelineImage,PipelineMaterial} from './generated/wire.js'
import type {WorldIR} from './scene/world.js'

// Preserve literal names for concrete camera definitions, including readonly
// tuples. The wire type also accepts tables assembled from project assets.
type Producer={
    readonly name:string
    readonly outputs:readonly PipelineImage[]
    readonly views:readonly Pick<LogicalView,'name'>[]
}
type LinearImage<T extends PipelineImage>=T extends unknown?'linear' extends T['stage']?T['name']:never:never
export function emissionFrom<const P extends Producer>(object:string,producer:P,options:{
    output:NoInfer<LinearImage<P['outputs'][number]>>,view:NoInfer<P['views'][number]['name']>,plane?:MaterialPlane
}):PipelineMaterial {
    const {output,view,plane}=options
    return {object,slot:'emission',source:{pipeline:producer.name,output,view},...(plane?{plane}:{})}
}

export function checkMaterials(plan:OutputPlan,world?:WorldIR){
    if(!plan.pipelines.some(p=>p.materials))return
    const objects=new Set(world?.instances.filter(x=>x.visible!==false).map(x=>x.name))
    const sources=new Map(plan.pipelines.map(p=>[p.name,p]))
    for(const p of plan.pipelines)if(p.materials){
        const bound=new Set<string>()
        for(const {object,source} of p.materials){
            const label='Material '+p.name+'/'+object
            if(!objects.has(object))throw Error(label+' needs a visible stage object')
            if(bound.has(object))throw Error(label+' has a duplicate emission binding')
            bound.add(object)
            const q=sources.get(source.pipeline)
            if(!q||p===q)throw Error(label+' needs another pipeline')
            if(!q.outputs.some(o=>o.name===source.output&&o.stage==='linear'))throw Error(label+' needs a linear image')
            if(!q.views.some(v=>v.name===source.view))throw Error(label+' has an unknown view')
        }
    }
}
