import {Renderer} from 'studio/renderer'
import {screen,scene,flatten,filterImage} from 'studio/shaders'
import {apply} from './filters/index.js'
import {settings} from './settings.js'

// Make the cross-device color resource explicit. The input assets stay
// local, including the unselected faces and mip levels.
const g=new Renderer()
const size={width:8,height:8} as const
const shape={...size,semantic:'linear',format:'rgba8-unorm'} as const
const color=g.image('color',shape)
const samples=g.image('samples',{...shape,samples:4})
const background=g.bind(screen,{},{})
g.draw({name:'resolve',vertices:3,vertex:background,fragment:g.bind(scene,{},{}),
    colors:[{view:samples,store:false,resolve:color}]})
const mip=g.slice(g.image('mipped',{...shape,width:16,height:16,mips:2}),0,1,1)
g.draw({name:'mip',vertices:3,vertex:background,fragment:g.bind(scene,{},{}),colors:[{view:mip}]})
const cube=g.image('cube',{...shape,cube:true,initial:Array.from({length:6*64},(_,i)=>0xff000010+(i>>6))})
const volume=g.image('volume',{...shape,depth:2,initial:Array.from({length:128},(_,i)=>0xff000020+(i>>6))})
const z=g.image('depth',{...size,format:'depth32-float',semantic:'depth',initial:Array<number>(64).fill(0x3f000000)})
const source=g.image('shared',shape)
g.dispatch('flatten',g.bind(flatten,{color,mip,sky:cube,volume,z,nearest:{min:'nearest',mag:'nearest'},packed:source},{}),[1,1,1])
const guide=g.buffer('guide',4,[11])
const target=g.image('target',shape)
const counters=g.buffer('counters',16)
const mode:string=settings.stages[0]
if(mode==='control'){
    const temporal=g.buffer('history',4,[0])
    g.dispatch('control',g.bind(filterImage,{source,guide,target,counters,temporal},
        {strength:7,ordinal:1,reset:1}),[1,1,1])
}else if(mode==='prism'||mode==='relay'){
    apply(g,'queue',{mode,views:[{source,guide,target,counters,id:'A'}]})
}else throw Error('expected a queue or the Slang control')
export default g.plan({image:{view:target,readback:true},stats:{view:counters,readback:true}})
