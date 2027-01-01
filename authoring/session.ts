/** A session combines renderer plans. Its clock events are supplied by the
 * embedding application. No world, game loop or device types are required. */
import {atDeclaration,declared} from './locations.js'
import {validateRenderer} from './renderer.js'
import type {RenderSession, RenderUnit, RenderLink, RendererIR} from './generated/renderer/wire.js'
export type {RenderSession, RenderUnit, RenderLink}

type Trigger={trigger:'display'}|{trigger:'fixed';frequencyHz:number}|
    {trigger:'event';event:string}|{trigger:'progressive';event:string;iterations:number;budgetUs:number;finalReadback?:boolean}
type Feed={input:string;producer:string;output:string}&(
    {selection:'current'|'exact'}|{selection:'latest';maxAgeUs:number;initial?:string}|
    {selection:'previous';initial:string})
export type Pipeline=Trigger&{name:string;graph:RendererIR;slots?:number;links?:readonly Feed[]}

function expect(ok:unknown,msg:string):asserts ok {if(!ok)throw Error(msg)}
function named(name:string){
    expect(/^[a-zA-Z0-9_.-]{1,96}$/.test(name),'Invalid renderer identifier '+name)
}
export function session(pipelines:readonly Pipeline[]):RenderSession{
    const units=pipelines.map(p=>declared({...p,slots:p.slots??3,links:(p.links??[]).map(f=>declared({...f},f))},p))
    const bundle:RenderSession={format:'studio-render-session',version:2,pipelines:units}
    validateSession(bundle)
    return bundle
}
export function validateSession(bundle:RenderSession){
    const units=new Map<string,RenderUnit>()
    for(const unit of bundle.pipelines)atDeclaration(unit,'pipeline '+unit.name,()=>{
        const {name,graph,slots,trigger,frequencyHz,event,budgetUs,iterations}=unit
        named(name)
        expect(!units.has(name),'Duplicate pipeline '+name)
        validateRenderer(graph)
        expect(Number.isInteger(slots)&&slots>=2&&slots<=64,name+' slot count')
        const progressive=trigger==='progressive'
        expect(progressive||unit.finalReadback===undefined,name+' finalReadback requires progressive')
        const triggered=progressive||trigger==='event'
        expect((trigger==='fixed')===(frequencyHz!==undefined)&&
            (frequencyHz===undefined||frequencyHz>=.001&&frequencyHz<=100000),name+' invalid frequency')
        expect(triggered===(event!==undefined),name+' invalid event')
        if(event!==undefined)named(event)
        expect(progressive===(budgetUs!==undefined)&&progressive===(iterations!==undefined)&&
            (!progressive||Number.isInteger(budgetUs)&&budgetUs!>0&&Number.isInteger(iterations)&&
                iterations!>0&&iterations!<=65536),name+' invalid progressive request')
        units.set(name,unit)
    })
    const done=new Set<string>(),stack:string[]=[]
    function visit(target:RenderUnit){
        if(done.has(target.name))return
        const at=stack.indexOf(target.name)
        expect(at<0,'Current dependency cycle '+[...stack.slice(at),target.name].join(' -> '))
        stack.push(target.name)
        const supplied=new Set<string>()
        for(const link of target.links)atDeclaration(link,'input '+target.name+'.'+link.input,()=>{
            const {input,producer,output,selection,initial,maxAgeUs}=link
            const site=producer+'.'+output+' -> '+target.name+'.'+input
            const source=units.get(producer)
            const port=target.graph.resources.find(r=>r.external&&r.name===input)
            const result=source?.graph.outputs.find(r=>r.name===output)
            expect(port&&source&&result&&!result.readback&&!supplied.has(input),site+' invalid link')
            supplied.add(input)
            const res=source.graph.resources[result.view.index]!
            const {mip,count}=result.view
            const extent=(size:number)=>Math.max(1,Math.floor(size/2**mip))
            expect(res.semantic===port.semantic&&res.format===port.format&&res.samples===port.samples&&
                (res.format==='buffer'?count===port.width:
                 port.mips===1&&count===port.layers&&
                 Boolean(res.cube&&result.view.first%6===0&&count%6===0)===Boolean(port.cube)&&
                 (res.depth===undefined?port.depth===undefined:extent(res.depth)===port.depth)&&extent(res.width)===port.width&&extent(res.height)===port.height),
                 site+' incompatible view')
            expect((selection==='latest')===(maxAgeUs!==undefined)&&
                (maxAgeUs===undefined||Number.isInteger(maxAgeUs)&&maxAgeUs>0),site+' invalid maximum age')
            if(initial!==undefined){
                named(initial)
                expect(selection==='latest'||selection==='previous',site+' unexpected initial value')
            }
            if(selection==='previous')expect(initial,site+' missing initial value')
            if(selection==='current'){
                expect(source.trigger!=='progressive'&&
                    (source.trigger==='display'||source.trigger===target.trigger&&
                    source.frequencyHz===target.frequencyHz&&source.event===target.event),site+' incompatible clocks')
                visit(source)
            }
        })
        stack.pop()
        done.add(target.name)
    }
    for(const unit of units.values())visit(unit)
}

/** Freeze the logical identity separately from physical batch indices.
 * A requested group is a hard boundary, and the device may split it further. */
export function viewBatches<const T extends {id:string}>(groups:readonly (readonly T[])[],width:number){
    expect(Number.isInteger(width)&&width>=1&&width<=32,'Invalid Multiview batch width')
    const seen=new Set<string>(),batches:{mask:number;views:readonly T[]}[]=[]
    for(const group of groups){
        expect(group.length,'Empty view group')
        for(const view of group){
            named(view.id)
            expect(!seen.has(view.id),'Duplicate view '+view.id)
            seen.add(view.id)
        }
        for(let i=0;i<group.length;i+=width){
            const views=group.slice(i,i+width)
            batches.push({mask:views.length===1?0:2**views.length-1,views})
        }
    }
    return batches
}
