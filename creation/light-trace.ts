import magnet from './magnet.js'
import {validate,schedule,shutter} from '../authoring/sdk.js'

// Re-photograph exactly the same performances. A short bright pulse at the
// end of a softer open interval keeps a distinct leading edge on the orb.
const lens=shutter({openSeconds:-.041,closeSeconds:.004,samples:20},
    t=>.24+.36*Math.sin(Math.PI*t)**2+3.8*Math.exp(-.5*((t-.908)/.044)**2))
const stills=[
    {name:'poise',at:1.58,capture:true},
    {name:'let-go',at:3.151,capture:true},
    {name:'in-flight',at:3.1875,capture:true},
    {name:'response',at:3.63,capture:true},
    {name:'rest',at:5.76,capture:true}
]
export default validate({...magnet,
    output:{...magnet.output,exposureEV:-.18,readNoise:.72,bits:14},
    sequence:schedule({...magnet.sequence,shutter:lens,
        sensor:{iso:160,exposureSeconds:.045,fNumber:3.2,focalLengthMm:48,
            fullWellElectrons:56000,shotNoise:true,seed:18},
        markers:[...magnet.sequence?.markers??[],...stills].sort((a,b)=>a.at-b.at)
    })
})
