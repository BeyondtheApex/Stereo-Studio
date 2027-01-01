import {Renderer} from '../../../authoring/renderer.js'
import {poses} from '../../../authoring/solver.js'
import {scene,guides,type Template,type Material,type Affine,type Buffer} from '../../../authoring/standard/index.js'
import {meshVertex} from '../../../authoring/standard/templates.js'
import {coverage,unlit,metallicRoughness} from '../../../authoring/standard/mipped.js'
import {characters,type CharacterOptions} from '../../../authoring/standard/character.js'
import {attach,ceramic} from 'studio/shaders'
import {layout as studio} from './Studio.js'
import {tint} from './Controls.js'

interface Paint {
    motion?:CharacterOptions['supply']
    body?:Pick<Material,'baseMap'|'normalMap'>
    glaze?:Pick<Material,'baseMap'>
}
export function placeActors(g:Renderer,z=0,source:(g:Renderer)=>Buffer=poses,paint:Paint={}){
    // Declared so that hosts can distinguish a culled port from a misspelling.
    g.externalBuffer('unusedMotion',64)
    const {vertices,meshes,materials}=characters(g,'cast',studio,{template:()=>metallicRoughness,supply:paint.motion})
    const painted:Template={name:'ceramic',vertex:meshVertex,depth:coverage,variants:[
        {channels:guides,shade:(graph,input)=>graph.bind(ceramic,input,{})}
    ]}
    const place=(x:number):Affine=>[[1,0,0,x],[0,1,0,0],[0,0,1,z]]
    const prepared=scene(g,{name:'stage',
        materials:[{...materials[0]!,...paint.body},...materials.slice(1),{...materials[0]!,template:unlit},
            {...materials[0]!,...paint.glaze,template:painted,custom:[.15,.55,1,0]}],
        objects:[
            {objectId:101,mesh:meshes[0]!,current:place(-1.6),palette:{0:1}},
            {objectId:102,mesh:meshes[1]!,current:place(.4),flags:1},
            {objectId:103,mesh:meshes[0]!,current:place(1.6),palette:{0:2}}
        ],
        supplyInstances:(name,{words,stride})=>{
            const stage=g.buffer('source',4*words.length,words)
            const result=g.buffer(name,4*words.length)
            g.dispatch('place',g.bind(attach,{stage,tint:tint.input(g),poses:source(g),result},{}),[4*words.length/stride,1,1])
            return result
        }
    })
    return {vertices,prepared}
}
