import type {Renderer} from '../../../authoring/renderer.js'
import {guides,indices,vertices,type Template,type Mesh,type Projection,type Vertex,type Affine} from '../../../authoring/standard/index.js'
import {meshVertex as vertex,coverage as depth,unlit as flat,
        metallicRoughness as lit} from '../../../authoring/standard/templates.js'
import {displaced,posterColor,posterGuides} from 'studio/shaders'
export {flat,lit}

export const poster:Template={
    name:'poster',vertex,depth,variants:[
        {channels:[],shade:(g,input)=>g.bind(posterColor,input,{})},
        {channels:guides,shade:(g,input)=>g.bind(posterGuides,input,{})}
    ]
}
export const shifted:Template={...flat,name:'shifted',vertex:(g,input)=>g.bind(displaced,input,{})}

export const width=80,height=48
export function project(shift=0,shear=0):Projection{
    return [[2/width,0,shear*2/width,shift*2/width-1],[0,2/height,0,-1],[0,0,1,0],[0,0,0,1]]
}
export function pose(x:number,y:number,w:number,h:number,z=.5):Affine{
    return [[w,0,0,x],[0,h,0,y],[0,0,1,z]]
}
export const views=[0,2].map(x=>({projection:project(x),position:[40,24,-500] as const}))
export function quad(g:Renderer,name='rect',split=false):Mesh{
    const data:Vertex[]=[]
    for(let i=0;i<(split?2:1);i++){
        for(const [x,y] of [[0,0],[1,0],[0,1],[1,1]] as const){
            data.push({position:[split?.5*(i+x):x,y,0],normal:[0,0,-1],tangent:[1,0,0,-1],uv:[x,y]})
        }
    }
    const unit=[0,1,2,2,1,3]
    return {vertices:vertices(g,name+'.vertices',data),
        indices:indices(g,name+'.indices',split?[...unit,...unit]:unit,data.length),
        parts:split?[{slot:0,count:6},{slot:1,first:6,count:6,offset:4}]:[{slot:0,count:6}]}
}
