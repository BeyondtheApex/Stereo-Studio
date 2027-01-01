import {runtime} from '../../authoring/runtime.js'
import {transforms} from './schema.js'
const row=(owner:number,...v:number[])=>({owner,words:[...new Uint32Array(new Float32Array(v).buffer)]})
export default runtime({fixedHz:120,
    entities:['origin','near','far'].map(name=>({name,space:'pieces'})),
    columns:[transforms.column([row(0,-12,2,0,0),row(1,2,2,.25,1),row(2,16,2,.5,2)])]})
