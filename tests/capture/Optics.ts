import {pointSpread,type LensTap} from '../../authoring/sdk.js'
import {photograph} from '../../creation/filigree.js'

if(false){
    // @ts-expect-error A tap requires x, y and weight.
    pointSpread([[0,1]])
    // @ts-expect-error Unknown precision policy.
    pointSpread([[0,1,2]],'performance')
}
const invalid:unknown[]=[
    [],null,[[1,2]],[[1,2,0]],[[1,2,-1]],[[.5,1,2]],[[0,8193,1]],
    [[0,0,Number.NaN]],[[0,0,Number.POSITIVE_INFINITY]],Array(65).fill([0,0,1]),
    [[1,2,1e-99],[0,0,1]],[[0,1,Number.MAX_VALUE],[0,-1,Number.MAX_VALUE]]
]
for(const input of invalid){
    let rejected=false
    try{pointSpread(input as LensTap[])}catch{rejected=true}
    if(!rejected)throw new Error('Accepted malformed lens '+JSON.stringify(input))
}
const taps:LensTap[]=[[0,0,3],[1,0,1]]
const native=pointSpread(taps)
const precise=pointSpread(taps,'nearestEven')
if(native.call.values.nearestEven!==false||precise.call.values.nearestEven!==true)throw new Error('Rounding must be opt-in')
if(JSON.stringify(native.call)!==JSON.stringify(pointSpread([[0,0,.75],[1,0,.25],[0,1,0]]).call))throw new Error('Weight normalization')
if(native.divisor!==1||native.output!=='linear'||native.inputs[0]!=='linear')throw new Error('Invalid lens signature')

// Build with authoring/build.mjs --out native.ir.json to render the same
// optical kernel with the platform attachment conversion as a control.
export default photograph('native')
