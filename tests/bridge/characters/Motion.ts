import {Renderer} from '../../../authoring/renderer.js'
import {motion} from 'studio/shaders'
import {layout} from './Studio.js'
import {placeActors} from './Placed.js'
import {portrait} from './Portrait.js'

export function produce(g:Renderer){
    const matrices=g.buffer('cast.jointWorld',layout.bytes.jointWorld)
    const channels=g.buffer('cast.shapeWeights',layout.bytes.shapeWeights)
    g.elements('produce',g.bind(motion,{matrices,channels},{}),Math.max(matrices.count/64,channels.count/4))
    return {matrices,channels}
}
const g=new Renderer()
const {matrices,channels}=produce(g)
export default portrait(g,placeActors(g,0,undefined,{
    motion:(key,name,bytes)=>key==='jointWorld'?matrices:key==='shapeWeights'?channels:g.externalBuffer(name,bytes)
}))
