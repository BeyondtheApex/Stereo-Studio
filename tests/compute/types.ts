import {water,ease,points,adjust} from './kernels/programs.js'
import {temporalKernel,resourceInput,sources,buffer,kernel,read,write,elements,groups,surfaceDraw,image,imageView,pixels,readImage,visibility,type BufferElement} from '../../authoring/sdk.js'

const palette=resourceInput(sources.skinPalette)
export const contract:typeof sources.skinPalette.format=palette.publication.format
// @ts-expect-error a versioned layout is mandatory even for native inputs
resourceInput({source:'external.packet'})
// @ts-expect-error every publication is read-only
kernel('immutable',{program:{file:'typecheck.slang'},grid:elements(1),ports:{a:{...palette,access:'write'}}})
// @ts-expect-error a consumer cannot replace a source with an image
kernel('mixed',{program:{file:'typecheck.slang'},grid:elements(1),ports:{a:{...palette,image:{resource:'x',mip:0,firstLayer:0,layers:1}}}})

// Stream names come from the reflected triple of read/read/write ports.
temporalKernel({name:'view',program:water,streams:{particles:sources.fluid}})
// @ts-expect-error the selected kernel has three input streams
temporalKernel({name:'missing',program:ease,params:{power:2},streams:{rigid:sources.rigid}})
// @ts-expect-error cannot introduce a source that has no reflected bindings
temporalKernel({name:'unknown',program:water,streams:{particles:sources.fluid,skin:sources.rigid}})
// @ts-expect-error opaque handles without a registered layout are invalid
temporalKernel({name:'format',program:water,streams:{particles:{source:'external.joints'}}})
// @ts-expect-error a temporal module cannot run as a regular kernel
kernel('temporal',{program:water,grid:elements(1),ports:{}})

const point={xy:'float2',value:'uint4'} as const
const row:BufferElement<typeof point>={xy:[1,2],value:[3,4,5,6]}
const typed=buffer('typed',{capacity:1,element:point,initial:[row]})
// @ts-expect-error the studio vertex format is generated from the renderer layout
surfaceDraw('wrongLayout',typed)
// @ts-expect-error a float2 is not a scalar
buffer('width',{capacity:1,element:'float2',initial:[2]})
// @ts-expect-error mandatory struct members come from the element declaration
buffer('missing',{capacity:1,element:point,initial:[{xy:[1,2]}]})
// @ts-expect-error wrong vector width in a record
buffer('size',{capacity:1,element:point,initial:[{xy:[1,2],value:[1,2]}]})
const rows=buffer('rows',{element:{xy:'float2',index:'uint'},capacity:1})
const work=buffer('work',{element:'uint',capacity:1})
const inputs={points:read(rows),work:write(work)}
kernel('valid',{program:points,grid:elements(rows),ports:inputs,params:{bias:0}})
// @ts-expect-error only Slang modules and explicit asset handles select code
kernel('bad',{program:{file:'kernel.txt'},grid:elements(typed),ports:{}})
// @ts-expect-error missing work output, unknown port
kernel('bad',{program:points,grid:elements(rows),ports:{points:read(rows),missing:write(work)},params:{bias:0}})
// @ts-expect-error a reflected writable buffer cannot be bound read-only
kernel('bad',{program:points,grid:elements(rows),ports:{points:read(rows),work:read(work)},params:{bias:0}})
// @ts-expect-error the record must match the input fields
kernel('bad',{program:points,grid:elements(typed),ports:{points:read(typed),work:write(work)},params:{bias:0}})
// @ts-expect-error the result slot expects uint elements
kernel('bad',{program:points,grid:elements(rows),ports:{points:read(rows),work:write(typed)},params:{bias:0}})
// @ts-expect-error missing mandatory reflected bias parameter
kernel('bad',{program:points,grid:elements(rows),ports:inputs})
// @ts-expect-error unknown parameter despite an otherwise valid layout
kernel('bad',{program:points,grid:elements(rows),ports:inputs,params:{bia:0}})

const texture=image('array',{width:3,height:5,layers:2,format:'r32-uint'})
export const typedFormat:'r32-uint'=texture.format
const changed=write(imageView(texture,{firstLayer:1,layers:1}))
kernel('ok',{program:adjust,grid:groups(1),ports:{changed}})
// @ts-expect-error element dispatch requires the SDK guard
kernel('bad',{program:adjust,grid:elements(1),ports:{changed}})
// @ts-expect-error guarded element kernels require an element count
kernel('bad',{program:points,grid:groups(1),ports:inputs,params:{bias:0}})
const floats=image('floats',{width:3,height:5,format:'r32-float'})
// @ts-expect-error r32f cannot satisfy a reflected r32ui image
kernel('bad',{program:adjust,grid:groups(1),ports:{changed:write(imageView(floats))}})
// @ts-expect-error a buffer cannot be bound to an image descriptor
kernel('bad',{program:adjust,grid:groups(1),ports:{changed:write(work)}})
// @ts-expect-error render targets and logical data images have distinct formats
image('invalid',{width:1,height:1,format:'negotiated'})
// @ts-expect-error the multisample count must be in the portable enum
image('samples',{width:1,height:1,format:'rgba8-unorm',samples:3})
// @ts-expect-error untyped native handles cannot be assigned an image binding
image('external',{width:2,height:2,format:'r32-float',life:'external'})
// @ts-expect-error use the buffer readback API for SSBOs
readImage('bad',typed)
// @ts-expect-error subrectangles belong to transfers, not shader descriptor ranges
read(pixels(texture,{x:0,y:0,width:2,height:2}))
// @ts-expect-error a descriptor has one logical source
kernel('badTexture',{program:{file:'typecheck.slang'},grid:elements(typed),ports:{a:{access:'read',image:imageView(texture),
    region:{resource:'typed',offset:0,bytes:4}}}})

const sensors=buffer('sensors',{element:'float4',capacity:12})
const centers=buffer('centers',{element:'float4',capacity:32})
const cull=visibility('cull',{spheres:centers,planes:sensors,vertices:3})
// @ts-expect-error visibility inputs require float4 bounds
visibility('badBounds',{spheres:typed,planes:sensors,vertices:3})
// @ts-expect-error compacted (index,mask) records are not float4 frustum planes
visibility('badFrustum',{spheres:centers,planes:cull.visible,vertices:3})
