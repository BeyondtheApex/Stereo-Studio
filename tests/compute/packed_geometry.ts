// Exercise packaging of a large persistent seed without changing the live
// counter view, the kernel layout, the camera or the number of primitives.
import base from './geometry.js'
import {asset,buffer} from '../../authoring/sdk.js'

const count=asset('words',Number)
const seed=buffer('tick',{element:'uint',capacity:count,length:1,life:'persistent',kind:'count',
    initial:Array<number>(count).fill(0)})
const plan=base.compute!
if(plan.buffers[0]?.name!==seed.name)throw Error('Missing persistent counter')
export default {...base,compute:{...plan,buffers:[seed,...plan.buffers.slice(1)]}}
