import {Renderer} from '../../../authoring/renderer.js'
import {transforms as schema} from '../../bridge/schema.js'
import {visible,project,stripe,identify,screen,invert} from 'studio/shaders'

const g=new Renderer()
const settings={format:'rgba8-unorm',width:7,height:5,semantic:'linear'} as const
const transforms=schema.input(g)
const inputColor=g.externalImage('screen',settings)
const filtered=g.image('filtered',settings)
const args=g.buffer('draw',20)
const size={width:32,height:16,layers:2}
const color=g.image('color',{...size,format:'rgba8-unorm',semantic:'linear'})
const ids=g.image('ids',{...size,format:'r32-uint',semantic:'data'})
const z=g.image('z',{...size,format:'depth32-float',semantic:'depth'})
const floats=(...values:number[])=>[...new Uint32Array(new Float32Array(values).buffer)]
const mesh=g.buffer('mesh',64,floats(0,0,0,1, 8,0,0,1, 0,12,0,1, 8,12,0,1))
const cameras=g.buffer('cameras',32,floats(1/16,1/8,0,0, 1/16,1/8,1,0))
const indices=g.buffer('indices',24,[0,1,2,2,1,3])
const declaration=g.describe(g.slice(indices,4,8))
if(declaration!==g.describe(indices)||!Object.isFrozen(declaration)||!Object.isFrozen(declaration.initial)||
   declaration.width!==24||declaration.initial?.[5]!==3||!g.describe(inputColor).external||
   g.describe(inputColor).semantic!=='linear'||g.describe(transforms).initial)throw Error('Resource declaration mismatch')
for(const view of [new Renderer().buffer('other',24),{...indices}]){
    let rejected=false
    try{g.describe(view)}catch(e){rejected=String(e).includes('Foreign renderer view')}
    if(!rejected)throw Error('Accepted a foreign declaration')
}
const fragment=g.bind(identify,{},{})
g.dispatch('visible',g.bind(visible,{transforms,arguments:args},{}),[1,1,1])
g.draw({name:'instances',vertex:g.bind(project,{transforms,mesh,cameras},{}),fragment,mask:3,
    indices,indirect:args,vertices:4,instances:3,colors:[{view:color},{view:ids}],depth:{view:z}})
g.draw({name:'stripe',vertex:g.bind(stripe,{},{}),fragment,vertices:3,mask:3,
    viewport:{x:1,y:6,width:30,height:4},
    colors:[{view:color,load:'load'},{view:ids,load:'load'}],depth:{view:z,load:'load'}})
g.draw({name:'filter',vertex:g.bind(screen,{},{}),fragment:g.bind(invert,{inputColor},{}),
    vertices:3,colors:[{view:filtered}]})
export default g.plan({image:{view:color,readback:true},ids:{view:ids,readback:true},depth:{view:z,readback:true},
    filtered:{view:filtered,readback:true}})
