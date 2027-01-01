// A 2D-array base mip, a different allocation's nonzero mip and selected
// layers, rectangular copy, cropped export and a mixed SSBO/texture pass.
import * as shaders from './kernels/programs.js'
import {buffer,clearImage,compute,computePlan,groups,image,imageView,kernel,pixels,read,
    readback,readImage,transferImage,update,write} from '../../authoring/sdk.js'

const base=image('base',{format:'r32-uint',width:9,height:5,layers:2,life:'static',
    words:Array.from({length:90},(_,i)=>i*53+17)})
const pyramid=image('pyramid',{format:'r32-uint',width:19,height:11,layers:4,mips:3})
const selected=imageView(pyramid,{mip:1,firstLayer:1,layers:2})
const layer=imageView(pyramid,{mip:1,firstLayer:2,layers:1})
const merged=image('merged',{format:'r32-uint',width:13,height:8})
const doubled=image('doubled',{format:'r32-uint',width:18,height:10})
const result=buffer('result',{element:'uint',capacity:45})
const rectangle={width:6,height:3}
export default compute(computePlan({
    buffers:[result],images:[base,pyramid,merged,doubled],
    steps:[
        kernel('produce',{grid:groups([3,2,2]),ports:{seed:read(base),dst:write(selected)},
            program:shaders.produce}),
        kernel('adjust',{grid:groups([3,2,1]),ports:{changed:update(layer)},
            program:shaders.adjust}),
        clearImage('zero',merged),
        transferImage('insert',pixels(layer,{x:2,y:1,...rectangle}),pixels(merged,{x:5,y:3,...rectangle})),
        transferImage('scale',layer,doubled,'nearest'),
        kernel('extract',{grid:groups([3,2,1]),ports:{inputLayer:read(layer),values:write(result),inputArray:read(selected)},
            program:shaders.extract}),
    ],
    readbacks:[readImage('range',selected),readImage('single',layer),readImage('merged',merged),
        readImage('crop',pixels(merged,{x:4,y:2,width:9,height:5})),readImage('large',doubled),
        readback('items',result)],
}))
