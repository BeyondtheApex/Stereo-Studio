import {Renderer,type View} from '../../../authoring/renderer.js'
import {indexed} from '../../../authoring/standard/indexed.js'
import {tableColor16} from 'studio/shaders'
import {tableScene,appendTargets} from './table-scene.js'

const g=new Renderer()
const {materials,objects}=tableScene(g)
function reject(action:()=>unknown,text:string){
    try{action()}catch(e){if(String(e).includes(text))return;throw e}
    throw Error('Accepted wrong sampled table '+text)
}
const table=materials.slice(0,16).map(m=>m.baseMap!.view)
const rows=g.buffer('dummy',64)
reject(()=>g.bind(tableColor16,{materials:rows,baseTable:table.slice(1)},{}),'Expected 16 images')
reject(()=>g.bind(tableColor16,{materials:rows,baseTable:[...table,table[0]!]},{}),'Expected 16 images')
// @ts-expect-error A descriptor table cannot be replaced by one texture.
reject(()=>g.bind(tableColor16,{materials:rows,baseTable:table[0]!},{}),'Expected 16 images')
// @ts-expect-error Every item must be an image.
reject(()=>g.bind(tableColor16,{materials:rows,baseTable:table.map(()=>rows)},{}),'Expected sampled image')
reject(()=>g.bind(tableColor16,{materials:rows,baseTable:table.map(()=>new Renderer().image('foreign',
    {width:1,height:1,semantic:'linear',format:'rgba8-unorm'}))},{}),'Foreign renderer view')
const outputs:Record<string,{view:View;readback:boolean}>={}
for(const strategy of ['direct','small','wide'] as const){
    appendTargets(g,outputs,strategy,objects,indexed(materials,strategy))
}
export default g.plan(outputs)
