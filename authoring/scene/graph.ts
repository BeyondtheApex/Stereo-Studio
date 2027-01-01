import {atDeclaration,declared} from '../locations.js'
import type {GraphNode,GraphOp} from '../generated/wire.js'
import {GraphOpValues} from '../generated/properties.js'
import {checkFilters,type FilterMap,type Kernel,type Divisor,type Reads,type ImageKind} from './filters.js'
import {allowed,choice,ensure,object} from './validate.js'

type Resource='skin'|'shadow'|'surface'|'post'|'mask'|'field'|'reduced'
type KindOf<K extends ImageKind,D extends Divisor=Divisor>=K extends 'linear'?D extends 1?'surface':'reduced':K
type Ports<I extends Reads>={-readonly [P in keyof I]:I[P] extends ImageKind?Handle<KindOf<I[P]>>:never}
export type Op=GraphOp
type Effect=Exclude<GraphOp,'skin'|'shadow'|'surface'|'capture'|'display'|'filter'>
const resource:unique symbol=Symbol('graph resource')
export type Handle<K extends Resource>={readonly id:string; readonly [resource]:K}
type Color=Handle<'surface'>|Handle<'post'>
const isEffect=(op:GraphOp):op is Effect=>op!=='skin'&&op!=='shadow'&&op!=='surface'&&
    op!=='capture'&&op!=='display'&&op!=='filter'

class Graph {
    private readonly known=new Set<Handle<Resource>>()
    readonly nodes:GraphNode[]=[]
    readonly filters:Record<string,Kernel>=Object.create(null)
    private emit<const K extends Resource>(id:string,op:Op,kind:K,refs:readonly Handle<Resource>[]):Handle<K>{
        const inputs=refs.map(ref=>{
            ensure(this.known.has(ref),id+' cannot use a resource from another graph')
            return ref.id
        })
        this.nodes.push(declared({id,op,inputs}))
        const handle=Object.freeze({id,[resource]:kind})
        this.known.add(handle)
        return handle
    }
    skin(id:string){return this.emit(id,'skin','skin',[])}
    shadow(id:string,skin:Handle<'skin'>){return this.emit(id,'shadow','shadow',[skin])}
    surface(id:string,skin:Handle<'skin'>,shadow?:Handle<'shadow'>){
        return this.emit(id,'surface','surface',shadow?[skin,shadow]:[skin])
    }
    filter<const I extends Reads,const O extends ImageKind,const D extends Divisor>(id:string,pass:Kernel<I,O,D>,...inputs:Ports<NoInfer<I>>):Handle<KindOf<O,D>>{
        const existing=this.filters[pass.name]
        ensure(!existing||existing===pass,'Conflicting definitions for '+pass.name)
        this.filters[pass.name]=pass
        const handle=this.emit(id,'filter',pass.output==='linear'?'surface':pass.output,inputs)
        this.nodes[this.nodes.length-1]!.kernel=pass.name
        return handle as Handle<KindOf<O,D>>
    }
    effect(id:string,op:Effect,input:Color){return this.emit(id,op,'post',[input])}
    glow(id:string,c:Color){return this.effect(id,'glow',c)}
    grade(id:string,c:Color){return this.effect(id,'grade',c)}
    film(id:string,c:Color){return this.effect(id,'film',c)}
    ink(id:string,c:Color){return this.effect(id,'ink',c)}
    custom(id:string,c:Color){return this.effect(id,'custom',c)}
    monochrome(id:string,c:Color){return this.effect(id,'monochrome',c)}
    display(id:string,c:Color):void{this.emit(id,'display','post',[c])}
    capture(id:string,c:Handle<'surface'>):void{this.emit(id,'capture','post',[c])}
}
export type RenderGraph=Omit<Graph,'nodes'|'filters'>
export function graph(build:(g:RenderGraph)=>void):GraphNode[]{
    const g=new Graph()
    build(g)
    return checkGraph(g.nodes,g.filters)
}

// Validate the raw export as well as typed construction. Resource types alone
// do not prevent cross-graph handles, stranded nodes or cycles in external IR.
export function checkGraph(nodes:GraphNode[],filters:FilterMap={}): GraphNode[] {
    checkFilters(filters)
    ensure(Array.isArray(nodes)&&nodes.length>=4&&nodes.length<=45,'graph size must be 4..45')
    const index=new Map<string, GraphNode>()
    for(const node of nodes)atDeclaration(node,'graph node '+node?.id,()=>{
        object(node,'node')
        allowed(node,node.op==='filter'?['id','op','inputs','kernel']:['id','op','inputs'],'node')
        const {id,op,inputs}=node
        ensure(typeof id==='string'&&/^[a-zA-Z_][a-zA-Z0-9_.-]{0,63}$/.test(id),'invalid node id')
        ensure(!index.has(id),'duplicate node '+id)
        choice(op,GraphOpValues,id+'.op')
        ensure(Array.isArray(inputs)&&inputs.length<=3&&inputs.every(x=>typeof x==='string'),id+' inputs must be node ids')
        if(op==='filter')ensure(typeof node.kernel==='string'&&Object.hasOwn(filters,node.kernel),id+' references an unknown filter')
        index.set(id,node)
    })
    const active=new Set<string>(), done=new Set<string>(), sorted:GraphNode[]=[]
    function visit(id:string){
        ensure(!active.has(id),'cycle at '+id)
        if(done.has(id)) return
        const node=index.get(id)
        ensure(node,'missing node '+id)
        active.add(id)
        atDeclaration(node,'graph node '+id,()=>{for(const other of node.inputs)visit(other)})
        active.delete(id)
        done.add(id)
        sorted.push(node)
    }
    for(const node of nodes) visit(node.id)
    for(const op of ['skin','surface','display','capture']){
        ensure(nodes.filter(v=>v.op===op).length===1,'expected exactly one '+op)
    }
    const shadow=nodes.filter(v=>v.op==='shadow').length
    ensure(shadow<=1,'expected at most one shadow')
    const count=nodes.filter(v=>v.op==='filter').length
    ensure(count<=32,'at most 32 filter nodes')
    ensure(nodes.length-4-shadow-count<=8,'at most eight effects')
    const consumed=new Map<string,number>()
    for(const node of nodes)atDeclaration(node,'graph node '+node.id,()=>{
        const {id,op,inputs}=node
        const src=inputs.map(i=>{
            const from=index.get(i)!
            if(from.op==='surface')return 'linear'
            if(from.op!=='filter')return from.op
            const filter=filters[from.kernel!]!
            if(op!=='filter')ensure(filter.divisor===1,'Output requires full resolution at '+id)
            return filter.output
        })
        for(const i of inputs)consumed.set(i,1+(consumed.get(i)??0))
        const valid=op==='skin'?src.length===0:
              op==='shadow'?src.length===1&&src[0]==='skin':
              op==='surface'?src.length===1+shadow&&src[0]==='skin'&&(!shadow||src[1]==='shadow'):
              op==='filter'?((pass:Kernel)=>src.length===pass.inputs.length&&pass.inputs.every((k,i)=>src[i]===k))(filters[index.get(id)!.kernel!]!):
              op==='capture'?src.length===1&&src[0]==='linear':
              src.length===1&&(src[0]==='linear'||isEffect(index.get(inputs[0]!)!.op))
        ensure(valid,id+' has wrong resource types or arity for '+op)
    })
    for(const node of nodes)atDeclaration(node,'graph node '+node.id,()=>{
        const {id,op}=node
        const uses=consumed.get(id)??0
        if(op==='surface'||op==='filter')ensure(uses>0,id+' must be part of the unique output path')
        else ensure(uses===(op==='skin'?1+shadow:op==='display'||op==='capture'?0:1),id+' must be part of the unique output path')
    })
    return sorted
}
