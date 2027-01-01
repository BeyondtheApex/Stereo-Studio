import {Renderer} from '../../../../authoring/renderer.js'
import {sampleGrid,miss,hit} from 'studio/shaders'

const width=1024,height=512
const g=new Renderer()
const scene=g.externalAcceleration('geometry')
const illumination=g.externalBuffer('lighting',width*height*4)
const outputImage=g.image('output',{width,height,format:'r32-uint',semantic:'data'})
g.trace('surface',{
    generation:g.bind(sampleGrid,{scene,illumination,outputImage},{}),
    misses:[g.bind(miss,{},{})],hits:[{closest:g.bind(hit,{},{})}]
},[width,height,1])
export default g.plan({surface:{view:outputImage,readback:false}})
