import {Renderer} from '../../../authoring/renderer.js'
import {texture} from '../../../authoring/standard/index.js'
import {placeActors} from './Placed.js'
import {portrait} from './Portrait.js'

const g=new Renderer()
const paint={
    body:{
        baseMap:texture(g.externalImage('fabric.base',{
            width:256,height:128,mips:9,format:'rgba8-srgb',semantic:'linear'
        }),'linear'),
        normalMap:texture(g.externalImage('fabric.normal',{
            width:32,height:32,mips:6,format:'rgba8-unorm',semantic:'data'
        }),'data')
    },
    glaze:{
        baseMap:texture(g.externalImage('glaze.base',{
            width:8,height:4,mips:4,format:'rgba16-float',semantic:'linear'
        }),'linear')
    }
}
export default portrait(g,placeActors(g,0,undefined,paint))
