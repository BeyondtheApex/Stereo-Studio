/** Native library authors can wrap these declarations in a normal TS package.
 * The wrapper owns the typed options and their encoding. It never loads a DLL. */
import type {View} from './renderer.js'
import type {RenderExternal,RenderExtension,RenderResource,RenderSlice,RenderRect,
    RenderAccess,RenderPassPort} from './generated/renderer/wire.js'

/** In a v2 manifest, name selects one pass from the shared DLL. The step
 * name and instance identify uses of that pass in the graph. */
export type PassPackage=Readonly<Omit<RenderExtension,'views'>&{views:Readonly<RenderExtension['views']>}>
type ResourceUse=Extract<RenderAccess,'sample'|'read'|'write'|'update'|'uniform'>
type Port=Readonly<{
    view:View
    access:ResourceUse
    rect?:Readonly<RenderRect>
}>
export type PassBinding=Readonly<{id?:string;ports:Readonly<Record<string,Port>>}>
export type ExternalPass=Readonly<{
    name:string
    extension:PassPackage
    /** Stable across swaps of output layers. Defaults to the step name. */
    instance?:string
    /** Opaque uint32 words, interpreted only by the selected module. */
    config?:readonly number[]
    budgetBytes?:number
    bindings:readonly PassBinding[]
    /** Force smaller groups without changing the module's declared capability. */
    batchWidth?:number
}>

export function externalStep(spec:ExternalPass,ref:(view:View)=>RenderSlice):RenderExternal{
    const {name,extension}=spec
    return {op:'external',name,instance:spec.instance??name,
        extension:{...extension,views:{...extension.views}},
        batchWidth:spec.batchWidth??extension.views.maxBatch,budgetBytes:spec.budgetBytes,config:[...spec.config??[]],
        bindings:spec.bindings.map(({id,ports})=>({id,ports:Object.entries(ports).map(([name,p])=>({
            name,access:p.access,view:ref(p.view),rect:p.rect&&{...p.rect}
        }))}))}
}

type Visit=(s:RenderSlice,site:string,write?:boolean)=>RenderResource
const key=(s:string)=>/^[A-Za-z_][A-Za-z0-9_.-]{0,95}$/.test(s)
const uint=(x:number)=>Number.isInteger(x)&&x>=0&&x<=0xffffffff
const writes=(p:RenderPassPort)=>p.access==='write'||p.access==='update'

export function validateExternal(step:RenderExternal,resources:RenderResource[],visit:Visit,used:Set<string>,queueOwners:Set<number>){
    const check=(ok:unknown,reason:string)=>{if(!ok)throw Error(step.name+' / '+reason)}
    const {extension:ext,bindings,instance,batchWidth}=step
    check(key(instance)&&!used.has(instance),'invalid or repeated instance '+instance)
    used.add(instance)
    const {mode,maxBatch}=ext.views
    const independent=mode==='independent',submitted=ext.execution==='external'
    check(ext.execution===undefined||ext.execution==='host'||submitted,'invalid execution mode')
    check(/^[a-zA-Z0-9_.-]{1,64}$/.test(ext.name)&&uint(ext.contract)&&ext.contract>0&&
        uint(ext.configVersion)&&ext.configVersion>0,'invalid extension contract')
    check(!ext.manifest.includes('\\')&&!ext.manifest.includes(':')&&ext.manifest.endsWith('.json')&&
        ext.manifest.split('/').every(s=>s!==''&&s!=='.'&&s!=='..'),'invalid extension manifest')
    check(['single','batch','independent'].includes(mode)&&typeof ext.views.history==='boolean'&&
        uint(maxBatch)&&maxBatch>0&&maxBatch<=(mode==='batch'?32:1)&&
        uint(batchWidth)&&batchWidth>0&&batchWidth<=maxBatch,'invalid batch width')
    check(bindings.length>=1&&bindings.length<=(independent?1:64),'invalid binding count')
    check(step.budgetBytes===undefined||uint(step.budgetBytes)&&step.budgetBytes>0,'invalid pass budget')
    check(step.config.length<=4096&&step.config.every(uint),'configuration must contain uint32 words')
    const ids=new Set<string>(),seen=new Map<number,RenderPassPort[]>()
    const prototype=bindings[0]!.ports
    const owner=new Map<number,number>()
    for(const [viewIndex,{id,ports}] of bindings.entries()){
        check(independent?id===undefined:id!==undefined&&key(id)&&!ids.has(id),'missing or repeated view id')
        if(id!==undefined)ids.add(id)
        check(ports.length>0&&ports.length<=64&&ports.length===prototype.length,'missing view ports')
        const names=new Set<string>()
        for(const [i,port] of ports.entries()){
            const {name,view:v,access:a,rect}=port,first=prototype[i]!
            const where=(id??instance)+' / '+name
            check(key(name)&&!names.has(name)&&name===first.name&&a===first.access,'port signature '+where)
            names.add(name)
            check(['sample','read','write','update','uniform'].includes(a),'invalid pass access '+where)
            const r=resources[v.index]
            if(!r)throw Error('Missing resource '+where)
            if(submitted){
                check(!r.external&&r.mips===1&&r.samples===1&&r.semantic!=='depth',
                    'external submission needs a dedicated local resource '+where)
                check(!queueOwners.has(v.index),'shared resource needs one queue owner '+where)
                const batch=Math.floor(viewIndex/batchWidth)
                check(!owner.has(v.index)||owner.get(v.index)===batch,'resource spans independent queue batches '+where)
                owner.set(v.index,batch)
            }
            const buffer=r.format==='buffer'
            check(r.format===resources[first.view.index]!.format&&
                r.samples===resources[first.view.index]!.samples,'inconsistent view type '+where)
            check(uint(v.index)&&uint(v.first)&&uint(v.count)&&uint(v.mip)&&v.count>0&&v.mip<r.mips&&
                v.first+v.count<=(buffer?r.width:r.layers),'port range '+where)
            if(buffer){
                check(!rect&&a!=='sample','invalid buffer use '+where)
            }else{
                check(!r.depth&&!r.cube&&!r.streamMips&&v.levels===undefined&&(!r.external||(!v.mip&&!v.first&&v.count===r.layers)),
                    'invalid pass image shape '+where)
                check(a==='sample'||(a!=='uniform'&&!r.external&&r.samples===1&&!r.format.startsWith('bc')&&
                    r.format!=='depth32-float'&&r.format!=='rgba8-srgb'),'invalid image use '+where)
                check(independent||v.count===1,'one image layer per view '+where)
                if(rect){
                    const width=Math.max(1,Math.floor(r.width/2**v.mip))
                    const height=Math.max(1,Math.floor(r.height/2**v.mip))
                    check([rect.x,rect.y,rect.width,rect.height].every(uint)&&rect.width>0&&rect.height>0&&
                        rect.x+rect.width<=width&&rect.y+rect.height<=height&&
                        (a!=='write'||(rect.width===width&&rect.height===height)),'invalid rectangle '+where)
                }
            }
            const group=seen.get(v.index)??[]
            for(const other of group){
                const b=other.view
                if(v.mip===b.mip&&v.first<b.first+b.count&&b.first<v.first+v.count)
                    check(!writes(port)&&!writes(other)&&a===other.access,'overlapping pass ports '+where)
            }
            group.push(port)
            seen.set(v.index,group)
            if(a!=='write')visit(v,where)
            if(writes(port))visit(v,where,true)
        }
        check(ports.some(writes),'a binding needs an observable write')
    }
    if(submitted){
        const counts=Array<number>(Math.ceil(bindings.length/batchWidth)).fill(0)
        for(const [index,group] of seen){
            const batch=owner.get(index)!
            counts[batch]=counts[batch]!+1
            check(counts[batch]!<=64,'external queue resource count')
            const resource=resources[index]!
            let end=0
            for(const {view,access} of group.sort((a,b)=>a.view.first-b.view.first)){
                check(access===group[0]!.access,'conflicting whole-resource access')
                check(view.first<=end,'unclaimed queue interval')
                end=Math.max(end,view.first+view.count)
            }
            check(end===(resource.format==='buffer'?resource.width:resource.layers),'partial queue ownership')
            queueOwners.add(index)
        }
    }
}
