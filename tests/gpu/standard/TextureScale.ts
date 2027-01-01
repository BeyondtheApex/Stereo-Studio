import {Renderer,type View} from '../../../authoring/renderer.js'
import {scene,forward,texture,type ObjectInstance,type Material} from '../../../authoring/standard/index.js'
import {indexed} from '../../../authoring/standard/indexed.js'
import {flat,quad,pose,views} from './layout.js'
import {pixel,texel} from './palette.js'

const g=new Renderer()
const mesh=quad(g)
const outputs:Record<string,{view:View}>={}
const fixed=Array.from({length:256},(_,i)=>g.image('static.'+i,{...pixel,initial:[texel(i,0)]}))
const live=Array.from({length:64},(_,i)=>g.externalImage('live.'+i,pixel))
for(const [count,updates] of [[16,0],[64,0],[256,0],[256,8],[256,64]] as const){
    const key='maps'+count+'_'+updates
    const materials:Material[]=Array.from({length:count},(_,i)=>({
        template:flat,baseMap:texture(i<updates?live[i]!:fixed[i]!,'linear')
    }))
    // 1,024 visible objects remain fixed when the number of textures grows.
    const objects:ObjectInstance[]=Array.from({length:1024},(_,i)=>({
        objectId:i+1,mesh,current:pose(i%32*2.4375,Math.floor(i/32)*1.5,2.25,1.4),palette:{0:i%count}
    }))
    for(const strategy of ['direct',count<=64?'small':'wide'] as const){
        const name=key+'.'+strategy
        const display=scene(g,{name,objects,materials:indexed(materials,strategy)})
        const {color}=forward(g,display,{name,width:320,height:192,views,
            lighting:{sun:[0,0,-1],radiance:[1,1,1]}})
        outputs[name]={view:color}
    }
}
export default g.plan(outputs)
