import type {ShaderEntry} from './renderer.js'
import {templates,type Layout} from './standard/sceneTemplates.js'

interface Vertex {
    readonly bytes:number
    readonly fields:readonly {readonly offset:number;readonly type:string;readonly spv:string}[]
}

// SurfaceVertex describes both the skin output and the native graphics input.
// Select fields by retained shader location, including position-only variants.
export function stageTemplates(shaders:Readonly<Record<string,ShaderEntry>>,vertex:Vertex){
    const layout:Layout={
        stride:vertex.bytes,
        attributes:vertex.fields.map(({offset,type,spv},location)=>{
            if(type!=='Float4'||spv!=='vec4')throw Error('Unexpected surface component at '+location)
            return {location,offset,scalar:'float32',lanes:4}
        })
    }
    return templates(shaders,{
        stream:()=>layout,
        sampler:(alias,name)=>{
            switch(name){
                case 'shadowSample':return 'linear-less-equal'
                case 'materialSampler':return 'trilinear-repeat'
                case 'screenClamp':case 'sourceSampler':case 'screenSampler':return 'linear-clamp'
                default:throw Error('Unknown stage sampler '+alias+'.'+name)
            }
        }
    })
}
