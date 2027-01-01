// Two GPU writes and one read. Both layouts use identical dispatch geometry,
// scalar operations, order and byte counts. No transfer between the passes.
import * as shaders from './kernels/programs.js'
import {asset,buffer,compute,computePlan,groups,image,kernel,read,readback,readImage,write}
    from '../../authoring/sdk.js'

const {layout,width,height,layers}=asset('settings',text=>JSON.parse(text) as {
    layout:'array'|'buffer';width:number;height:number;layers:number
})
if((layout!=='array'&&layout!=='buffer')||layers<2)throw Error('Expected array and SSBO comparison')
const capacity=width*height*layers
const useTexture=layout==='array'
const view=(name:string)=>image(name,{format:'r32-uint',width,height,layers})
const flat=(name:string)=>buffer(name,{element:'uint',capacity})
const src=flat('input'),dst=flat('result')
const pixels=view('input'),output=view('result')
const common={grid:groups([Math.ceil(width/8),Math.ceil(height/8),layers]),
    params:{width,height}}
export default compute(computePlan({
    buffers:useTexture?[]:[src,dst],images:useTexture?[pixels,output]:[],
    steps:useTexture?[
        kernel('seed',{...common,ports:{dst:write(pixels)},program:shaders.seedTexture}),
        kernel('transform',{...common,ports:{src:read(pixels),dst:write(output)},program:shaders.mapTexture}),
    ]:[
        kernel('seed',{...common,ports:{dst:write(src)},program:shaders.seedFlat}),
        kernel('transform',{...common,ports:{src:read(src),dst:write(dst)},program:shaders.mapFlat}),
    ],
    readbacks:[useTexture?readImage('values',output):readback('values',dst)],
}))
