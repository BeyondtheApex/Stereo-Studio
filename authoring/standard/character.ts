/** Optional imported-character adapter. The regular scene(), forward() and
 * custom materials consume its Mesh values exactly like procedural geometry. */
import type {Renderer} from '../renderer.js'
import {characterSkin} from 'studio/shaders'
import {check,uint,type Buffer,type V4} from './records.js'
import {texture,type Material,type Mesh,type Template,type Texture} from './materials.js'

interface SourceMap {
    readonly port:string
    readonly width:number
    readonly height:number
    readonly mips:number
}
export interface CharacterMaterial {
    readonly name:string
    readonly base:V4
    readonly roughness:number
    readonly metallic:number
    readonly normalScale:number
    readonly mode:'opaque'|'clip'|'alpha'
    readonly cutoff?:number
    readonly doubleSided:boolean
    readonly baseMap?:SourceMap
    readonly normalMap?:SourceMap
    readonly packedMap?:SourceMap
}
interface Section {readonly vertices:number;readonly parts:Mesh['parts']}
export interface CharacterLayout {
    readonly version:1
    readonly groups:number
    readonly bytes:Readonly<Record<'world'|'rest'|'jointWorld'|'shapeRows'|'shapeDeltas'|'shapeWeights'|
        'correctedSkin'|'batches'|'indices',number>>
    readonly actors:readonly Section[]
    readonly materials:readonly CharacterMaterial[]
}
export interface SkinInputs {
    world:Buffer
    rest:Buffer
    jointWorld:Buffer
    shapeRows:Buffer
    shapeDeltas:Buffer
    shapeWeights:Buffer
    correctedSkin:Buffer
    batches:Buffer
}

/** Same production skin entry, including sparse shape deltas, alternate
 * sleeve weights and independent palettes for shared actors. A caller may
 * substitute GPU-produced weights or matrices without supplying an ECS. */
export function deform(g:Renderer,name:string,source:SkinInputs,layout:CharacterLayout){
    const {actors,groups,bytes}=layout
    check(layout.version===1&&actors.length>0,'Unknown or empty character layout')
    const lanes=characterSkin.threads[0]
    const total=actors.reduce((sum,a)=>sum+uint(a.vertices,'actor vertices'),0)
    check(actors.every(a=>a.vertices>0)&&groups===actors.reduce((n,a)=>n+Math.ceil(a.vertices/lanes),0),
        'Character dispatch differs from layout')
    for(const key of Object.keys(source) as (keyof SkinInputs)[]){
        check(source[key].count===bytes[key],'Character range mismatch '+key)
    }
    check(bytes.rest%96===0&&actors.every(a=>bytes.rest>=96*a.vertices)&&bytes.rest<=96*total&&
        bytes.jointWorld%64===0&&bytes.jointWorld>=64*actors.length&&bytes.world>0&&
        bytes.shapeRows===bytes.rest/12&&bytes.shapeDeltas%32===0&&bytes.correctedSkin%32===0&&
        bytes.shapeWeights%4===0&&bytes.batches===(actors.length===1?1:groups)*32,
        'Invalid character storage')
    const skinned=g.buffer(name+'.vertices',64*uint(total,'skinned vertex count'))
    g.dispatch(name+'.skin',g.bind(characterSkin,{...source,skinned},{}),[groups,1,1])
    return skinned
}

export interface CharacterOptions {
    template:(material:CharacterMaterial,index:number)=>Template
    previous?:Buffer
    // The host can delegate jointWorld or shapeWeights independently.
    // Keep their qualified names and supply one whole stream. For custom
    // names, arbitrary packed slices or a different importer use deform().
    supply?:(slot:keyof SkinInputs,name:string,bytes:number)=>Buffer
}
/** Connect a cold import's exact sections and material roles. Texture
 * sampling decodes sRGB once, in hardware. Normals and ORM stay linear data. */
export function characters(g:Renderer,name:string,layout:CharacterLayout,options:CharacterOptions){
    const {bytes}=layout
    let offset=0
    for(const actor of layout.actors){
        check(actor.parts.length>0&&actor.parts.every(p=>(p.offset??0)===offset&&
            uint(p.slot,'material')<layout.materials.length&&uint(p.count,'indices')>0&&
            uint(p.first??0,'first')+p.count<=bytes.indices/4),'Invalid character section')
        offset+=actor.vertices
    }
    const slot=(key:keyof SkinInputs)=>{
        const port=name+'.'+key
        const view=options.supply?options.supply(key,port,bytes[key]):g.externalBuffer(port,bytes[key])
        const desc=g.describe(view)
        check(!view.first&&view.count===desc.width&&desc.name===port,'Incompatible character source '+port)
        return view
    }
    const vertices=deform(g,name,{
        world:slot('world'),rest:slot('rest'),jointWorld:slot('jointWorld'),shapeRows:slot('shapeRows'),
        shapeDeltas:slot('shapeDeltas'),shapeWeights:slot('shapeWeights'),correctedSkin:slot('correctedSkin'),
        batches:slot('batches')
    },layout)
    const indices=g.externalBuffer(name+'.indices',bytes.indices)
    const maps=new Map<string,Texture<'linear'|'data'>>()
    function load<E extends 'linear'|'data'>(map:SourceMap|undefined,encoding:E):Texture<E>|undefined{
        if(!map)return
        const {port,width,height,mips}=map
        let result=maps.get(port)
        if(!result){
            const image=g.externalImage(name+'.'+port,{width,height,mips,
                format:encoding==='linear'?'rgba8-srgb':'rgba8-unorm',semantic:encoding})
            result=texture(image,encoding)
            maps.set(port,result)
        }
        const info=g.describe(result.view)
        check(result.encoding===encoding&&info.width===width&&info.height===height&&info.mips===mips,
            'Incompatible imported map '+port)
        return result as Texture<E>
    }
    const materials=layout.materials.map((m,index):Material=>({
        template:options.template(m,index),base:m.base,roughness:m.roughness,metallic:m.metallic,
        normalScale:m.normalScale,mode:m.mode,cutoff:m.cutoff,sampler:'trilinear-repeat',cull:m.doubleSided?'none':'back',
        baseMap:load(m.baseMap,'linear'),normalMap:load(m.normalMap,'data'),packedMap:load(m.packedMap,'data')
    }))
    const meshes=layout.actors.map(({parts}):Mesh=>({vertices,indices,parts,previous:options.previous}))
    return {vertices,meshes,materials}
}
