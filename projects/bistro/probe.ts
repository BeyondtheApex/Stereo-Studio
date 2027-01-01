import {Renderer} from 'studio/renderer'
import {calibration} from 'studio/shaders'
import {upscale} from './fsr.js'
const g=new Renderer()
const frame=g.externalBuffer('frame',14*16)
const size={width:1280,height:720}
const color=g.image('color',{...size,format:'rgba16-float',semantic:'linear'})
const depth=g.image('depthValue',{...size,format:'r32-float',semantic:'data'})
const motion=g.image('motion',{...size,format:'rg16-float',semantic:'data'})
const reactive=g.image('reactive',{...size,format:'r8-unorm',semantic:'data'})
g.dispatch('chart',g.bind(calibration,{frame,color,depth,motion,reactive},{}),[160,90,1])
const result=upscale(g,{color,depth,motion,reactive},{width:1920,height:1080},
    {near:.05,far:200,fov:1,fps:60,phases:18,sharpness:0})
export default g.plan({image:{view:result,readback:true}})
