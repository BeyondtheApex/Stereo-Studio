import {Renderer,type View,type RenderTextureTable} from '../../../authoring/renderer.js'
import {indexed} from '../../../authoring/standard/indexed.js'
import {bindless} from '../../../authoring/standard/bindless.js'
import {runtimeColor} from 'studio/shaders'
import {tableScene,appendTargets} from '../standard/table-scene.js'

const g=new Renderer()
const {materials,objects}=tableScene(g)
const outputs:Record<string,{view:View;readback:boolean}>={}
for(const strategy of ['direct','small','wide'] as const)
    appendTargets(g,outputs,strategy,objects,indexed(materials,strategy))
const layouts:Record<string,RenderTextureTable>={
    runtime:{capacity:35},
    partial:{capacity:256,partial:true},
    variable:{capacity:256,variable:35},
    late:{capacity:256,variable:40,partial:true,updateAfterBind:true}
}
for(const [key,layout] of Object.entries(layouts))
    appendTargets(g,outputs,key,objects,bindless(materials,layout))

function reject(fn:()=>unknown,reason:string){
    try{fn()}catch(e){if(String(e).includes(reason))return;throw e}
    throw Error('Accepted invalid runtime table '+reason)
}
const views=materials.map(m=>m.baseMap!.view)
reject(()=>g.table(views,{capacity:256}),'invalid runtime table')
reject(()=>g.table(views,{capacity:256,variable:34,partial:true}),'invalid runtime table')
reject(()=>g.table(views,{capacity:256,variable:257,partial:true}),'invalid runtime table')
reject(()=>g.table([],{capacity:256,partial:true}),'invalid runtime table')
reject(()=>bindless(materials,{capacity:34}),'Invalid runtime material table')
const rows=g.buffer('dummy',64)
// @ts-expect-error Runtime arrays require an explicit descriptor layout.
reject(()=>g.bind(runtimeColor,{materials:rows,baseTable:views},{active:35}),'Expected runtime table')
export default g.plan(outputs)
