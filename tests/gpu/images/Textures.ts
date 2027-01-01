import {Renderer,validateRenderer} from '../../../authoring/renderer.js'
import {stamp,inspect} from 'studio/shaders'

const g=new Renderer()
const base={width:4,height:4,mips:3,format:'r32-float',semantic:'data'} as const
const probes=g.externalImage('probes',{...base,cube:true,layers:12})
const volume=g.externalImage('volume',{...base,depth:4})
const shape=g.image('shape',{...base,depth:4})
const stamped=g.slice(shape,0,1,1)
const shadow=g.image('shadow',{width:1,height:1,format:'depth32-float',semantic:'depth',initial:[0x3f000000]})
const sky=g.levels(g.slice(probes,6,6),1,2)
const face=g.levels(g.slice(probes,4,1),1,1)
const samples=g.buffer('samples',9*16)
const args={sky,probes,face,volume,stamped,shadow,samples,
    point:{u:'repeat',v:'mirror',w:'border'},
    edge:{min:'linear',mag:'linear',mip:'linear',bias:0},
    lod:{minLod:1,maxLod:1},
    compareDepth:{compare:'less-equal'}} as const
g.dispatch('stamp',g.bind(stamp,{cells:stamped},{}),[2,2,2])
g.dispatch('inspect',g.bind(inspect,args,{}),[1,1,1])
const program=g.plan({samples:{view:samples,readback:true},shape:{view:stamped,readback:true}})
function reject(key:string,fn:()=>unknown){
    try{fn()}catch(e){if(String(e).includes(key))return;throw e}
    throw Error('Accepted '+key)
}
reject('mip range',()=>g.levels(sky,1,2))
reject('view mismatch',()=>g.bind(inspect,{...args,sky:g.slice(probes,1,6)},{}))
reject('view mismatch',()=>g.bind(inspect,{...args,probes:volume},{}))
reject('view mismatch',()=>g.bind(inspect,{...args,volume:face},{}))
reject('sampler range',()=>g.bind(inspect,{...args,lod:{minLod:2,maxLod:1}},{}))
reject('sampler range',()=>g.bind(inspect,{...args,lod:{anisotropy:0}},{}))
reject('sampler range',()=>g.bind(inspect,{...args,lod:{bias:Infinity}},{}))
reject('uninitialized',()=>{
    const doc:typeof program=JSON.parse(JSON.stringify(program))
    const step=doc.steps[1]!
    if(step.op==='compute')step.kernel.args.find(a=>a.name==='stamped')!.view!.levels=2
    validateRenderer(doc)
})
if(false){
    // @ts-expect-error Addressing modes are independent per axis.
    g.bind(inspect,{...args,lod:{v:'invalid'}},{})
}
export default program
