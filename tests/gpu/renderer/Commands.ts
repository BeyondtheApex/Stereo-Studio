import {Renderer} from '../../../authoring/renderer.js'
import {triangle,solid,apply,issue} from 'studio/shaders'

const g=new Renderer()
const commands=g.buffer('commands',28*4)
g.elements('issue',g.bind(issue,{commands},{}),1)
const values=g.buffer('values',76,Array.from({length:19},(_,i)=>i))
const args=(offset:number,size:number)=>g.slice(commands,offset*4,size*4)
function transform(name:string,offset:number){
    const result=g.buffer(name,76)
    g.copy(name+'-fallback',values,result)
    const pass=g.bind(apply,{values,result},{scale:3,bias:7})
    g.dispatch(name,pass,{indirect:args(offset,3),limit:[2,1,1]})
    return result
}
const valid=transform('valid',1)
const over=transform('over',4)
const empty=transform('empty',7)
g.elements('skip',g.bind(apply,{values,result:empty},{scale:1,bias:99}),0)
const packed=g.buffer('packed',152)
g.copy('left',over,g.slice(packed,0,76))
g.copy('right',empty,g.slice(packed,76,76))
const indices=g.buffer('indices',24,[0,1,3,0,1,2])
const vertex=g.bind(triangle,{},{}),fragment=g.bind(solid,{},{})
function raster(name:string,offset:number,indexed:boolean){
    const view=g.image(name,{format:'rgba8-unorm',width:96,height:64,semantic:'linear'})
    g.draw({name,vertex,fragment,vertices:3,indices:indexed?indices:undefined,
        indirect:args(offset,indexed?5:4),colors:[{view}]})
    return {view,readback:true}
}
const outputs={
    numbers:{view:valid,readback:true},fallback:{view:packed,readback:true},
    draw:raster('draw',10,false),tooMany:raster('tooMany',14,false),
    indexed:raster('indexed',18,true),badIndex:raster('badIndex',23,true)
}
if(false){
    // @ts-expect-error Capture switches must be booleans.
    g.plan(outputs,{labels:'on'})
}
const probe=g.plan(outputs,{graph:true}).diagnostics
if(!probe?.graph||probe.labels||probe.timing||probe.resources)throw Error('Independent graph capture')
export default g.plan(outputs)
