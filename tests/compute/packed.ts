// One immutable bit pattern, two distinct GPU resources. The package should
// hold a single file and the uploader must initialize both resources once.
import * as shaders from './kernels/programs.js'
import {buffer,kernel,compute,computePlan,image,read,readback,readImage,elements,write} from '../../authoring/sdk.js'

const width=128,height=64,layers=2
const capacity=width*height*layers
const initial=Array.from({length:capacity},(_,i)=>(Math.imul(i,2654435761)+0x80ff0001)>>>0)
const table=buffer('table',{element:'uint',capacity,life:'static',initial})
const atlas=image('atlas',{width,height,layers,life:'static',format:'r32-uint',words:initial})
const output=buffer('result',{element:'uint',capacity})
export default compute(computePlan({
    buffers:[table,output],images:[atlas],
    steps:[kernel('joinInputs',{grid:elements(output),params:{width,height},ports:{
        source:read(table),tex:read(atlas),dst:write(output)},
        program:shaders.joinInputs})],
    readbacks:[readback('combined',output),readback('raw',table),readImage('planes',atlas)],
}))
