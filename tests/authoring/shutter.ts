import magnet from '../../creation/magnet.js'
import {validate,schedule} from '../../authoring/sdk.js'
import {rotary,shutter,checkShutter} from '../../authoring/scene/shutter.js'

function reject(f:()=>unknown){
    try{f()}catch(e){if(e instanceof Error&&/shutter/i.test(e.message))return;throw e}
    throw new Error('Shutter test accepted invalid parameters')
}
const three=rotary(24,180,3,'triangle')
if(three.openSeconds!==-1/96||three.closeSeconds!==1/96)throw new Error('Incorrect shutter angle')
for(const samples of [-1,0,.5,129,Infinity])reject(()=>checkShutter({...three,samples}))
for(const curve of [[1,2],[0,0,0],[1,-1,1],[NaN,1,1]])reject(()=>schedule({shutter:{...three,curve}}))
reject(()=>shutter(three,()=>Infinity))
reject(()=>rotary(0,180,5))
reject(()=>rotary(24,361,5))
reject(()=>checkShutter({...three,openSeconds:three.closeSeconds}))
if(false){
    // @ts-expect-error callbacks are baked before the IR boundary
    schedule({shutter:{...three,curve:()=>1}})
    // @ts-expect-error custom response returns a scalar
    shutter(three,()=>[1,2])
    // @ts-expect-error exposure reference convention
    rotary(30,90,8,'box','middle')
}
export default validate({...magnet,sequence:schedule({...magnet.sequence,
    photoHz:30,shutter:rotary(30,360,4,'triangle')
})})
