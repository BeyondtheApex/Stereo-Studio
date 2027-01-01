import * as shaders from 'studio/shaders'
import {templates} from '../../authoring/standard/sceneTemplates.js'
import {layout} from '../gpu/renderer/interleaved.js'

function reject(f:()=>unknown,why:string){
    try{f()}catch(e){
        if(e instanceof Error&&e.message.includes(why))return
        throw e
    }
    throw Error('Missing diagnostic '+why)
}
reject(()=>templates(shaders),'Missing vertex layout')
reject(()=>templates(shaders,{stream:()=>({stride:32,attributes:layout.attributes.slice(1)})}),
    'Missing vertex attribute')

export default templates(shaders,{
    stream:()=>layout,
    sampler:(_,name)=>{
        switch(name){
            case 'linearClamp':return 'linear-clamp'
            case 'wrapped':return 'trilinear-repeat'
            case 'compareDepth':return 'linear-less-equal'
            default:return 'nearest-clamp'
        }
    }
})
