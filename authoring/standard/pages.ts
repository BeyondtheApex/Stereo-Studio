import {check} from './records.js'
import {guides,type Maps,type Material,type SurfaceInputs,type Template,type Variant} from './materials.js'
import {unlit,metallicRoughness} from './templates.js'

export function table(m:Maps){
    check(m.baseTable,'Expected sampled material table')
    return {materials:m.materials,baseTable:m.baseTable,materialSampler:m.materialSampler}
}
export function surface(m:Maps){
    return {...table(m),normalMap:m.normalMap,packedMap:m.packedMap}
}
export function lighting(m:SurfaceInputs){
    return {...surface(m),views:m.views,lighting:m.lighting,lights:m.lights,shadowMap:m.shadowMap}
}
interface Passes {
    depth:NonNullable<Template['depth']>
    color:Variant['shade']
    id:Variant['shade']
    guides:Variant['shade']
    litColor:Variant['shade']
    litId:Variant['shade']
    litGuides:Variant['shade']
}
export function pageVariants(size:number,entries:Passes,suffix=String(size)){
    const {depth}=entries
    const flat:Template={...unlit,depth,baseTableSize:size,name:'unlit'+suffix,variants:[
        {channels:[],shade:entries.color},
        {channels:['id'],shade:entries.id},
        {channels:guides,shade:entries.guides}
    ]}
    const lit:Template={...metallicRoughness,depth,baseTableSize:size,name:'metallicRoughness'+suffix,variants:[
        {channels:[],shade:entries.litColor},
        {channels:['id'],shade:entries.litId},
        {channels:guides,shade:entries.litGuides}
    ]}
    return new Map([[unlit,flat],[metallicRoughness,lit]])
}

export function selectPages(materials:readonly Material[],variants:Map<Template,Template>):readonly Material[]{
    return materials.map(m=>({...m,template:variants.get(m.template)??m.template}))
}
