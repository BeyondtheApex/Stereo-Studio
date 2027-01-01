import {Renderer} from 'studio/renderer'
import {integrate} from 'studio/shaders'
import {sceneInputs} from './geometry.js'
import {settings} from './settings.js'

const g=new Renderer()
const {inputs,maps,textures}=sceneInputs(g)
const {stats}=settings
const frame=g.externalBuffer('frame',14*16)
const fieldOut=g.buffer('fieldOut',stats.probes*48)
const sky=g.externalImage('sky',{width:256,height:128,mips:7,format:'rgba16-float',semantic:'linear'})
const horizon={min:'linear',mag:'linear',mip:'linear',u:'repeat',v:'clamp'} as const
const world=g.externalAcceleration('world')
g.dispatch('integrate',g.bind(integrate,{
    frame,objects:inputs.objects!,vertices:inputs.vertices!,indices:inputs.indices!,materials:inputs.materials!,
    volumes:inputs.volumes!,world,sky,maps,textures,horizon,fieldOut
},{}),[stats.probes,1,1])
export default g.plan({field:{view:fieldOut,readback:true}})
