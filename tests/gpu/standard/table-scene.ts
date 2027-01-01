import {Renderer,type View} from '../../../authoring/renderer.js'
import {scene,forward,guides,rgba8,type ObjectInstance,type Material} from '../../../authoring/standard/index.js'
import {lit,flat,quad,pose,views,width,height} from './layout.js'

export function tableScene(g:Renderer){
    const mesh=quad(g)
    const materials:Material[]=[],objects:ObjectInstance[]=[]
    for(let i=0;i<35;i++){
        const texel=(0xff000000|(7*i+9)|((250-5*i)<<8)|((4*i+3)<<16))>>>0
        const clip=i%7===6
        const map=rgba8(g,'base.'+i,2,1,[clip?0:texel,texel],i%5===3?'srgb':'linear')
        materials.push({template:i%2?lit:flat,mode:clip?'clip':'opaque',baseMap:map,roughness:.6})
        objects.push({objectId:i+1,mesh,current:pose(2+i%7*10,2+Math.floor(i/7)*9,8,6),palette:{0:i}})
    }
    return {materials,objects}
}
export function appendTargets(g:Renderer,outputs:Record<string,{view:View;readback:boolean}>,strategy:string,
                              objects:readonly ObjectInstance[],materials:readonly Material[]){
    const display=scene(g,{name:strategy,objects,materials})
    for(const [variant,channels] of [['base',[]],['pick',['id']],['all',guides]] as const){
        const name=strategy+'.'+variant
        const target=forward(g,display,{name,width,height,views,channels,prepass:variant==='all',
            lighting:{sun:[0,0,-1],radiance:[1,1,1]}})
        for(const key of ['color','depth',...channels] as const){
            const view=target[key]
            if(!view)throw Error('Missing channel '+key)
            outputs[name+'.'+key]={view,readback:true}
        }
    }
}
