import {Renderer} from '../../../authoring/renderer.js'
import {elements} from '../../../authoring/indirect.js'
import {tiles} from './schema.js'
import {prepareRows,moveRows,projectRows,identifyRows} from 'studio/shaders'

export function program(capacity:number,width:number,height:number,pitch:readonly [number,number],hostCount=false){
    const g=new Renderer()
    const source=tiles(capacity).counted(g)
    const settings=g.externalBuffer('settings',16)
    const request=g.buffer('requested',4)
    const transformed=g.buffer('transformed',capacity*source.stride)
    const prepare=g.bind(prepareRows,{length:source.length,settings,request,transformed},{})
    const reject=(action:()=>unknown)=>{
        try{action()}catch{return}
        throw Error('Expected workload rejection')
    }
    reject(()=>tiles(capacity).counted(g,'same','same'))
    reject(()=>new Renderer().groupWidth(prepare))
    reject(()=>elements(g,{name:'negative',count:request,capacity:0,kernel:()=>prepare}))
    reject(()=>elements(g,{name:'oversized',count:settings,capacity,kernel:()=>prepare}))
    g.elements('prepare',prepare,capacity)
    const jobs=elements(g,{name:'move',count:hostCount?source.length:request,capacity,vertices:6,
        kernel:status=>g.bind(moveRows,{rows:source.records,settings,status,transformed},{})})
    const image=g.image('image',{width,height,layers:2,format:'r32-uint',semantic:'data'})
    g.draw({name:'draw',vertices:6,instances:capacity,mask:3,indirect:jobs.draw,
        vertex:g.bind(projectRows,{visible:transformed,status:jobs.status},{extent:[width,height],pitch}),
        fragment:g.bind(identifyRows,{},{}),colors:[{view:image}]})
    if(false){
        // @ts-expect-error An image cannot provide the record count.
        elements(g,{name:'bad',capacity,count:image,kernel:()=>g.bind(prepareRows,{length:source.length,settings,request,transformed},{})})
        // @ts-expect-error Dispatch geometry comes from the compute entry.
        g.groupWidth(g.bind(identifyRows,{},{}))
    }
    return g.plan({status:{view:jobs.status,readback:true},rows:{view:transformed,readback:true},
        image:{view:image,readback:true}})
}
