import {Renderer,imageBytes,validateRenderer} from '../../../authoring/renderer.js'
import {fields,radiance,screen,decodeBlocks} from 'studio/shaders'
const g=new Renderer()
const size={width:3,height:3,semantic:'data'} as const
const coverage=g.image('coverage',{...size,format:'r8-unorm',initial:Uint8Array.from({length:9},(_,i)=>17*i)})
const classes=g.image('classes',{...size,format:'rg8-unorm',initial:Uint8Array.from({length:18},(_,i)=>255-i)})
const motion=g.image('motion',{...size,format:'rg16-float'})
const luminance=g.image('luminance',{...size,format:'r16-float'})
const distance=g.image('distance',{...size,format:'r32-float'})
const mask=g.image('mask',{...size,format:'r8-unorm'})
const edges=g.image('edges',{...size,format:'rg8-unorm'})
g.dispatch('fields',g.bind(fields,{motion,luminance,distance,mask,edges,coverage,classes},{}),[3,3,1])
const light=g.image('radiance',{...size,format:'r11g11b10-float',semantic:'linear'})
g.draw({name:'light',vertices:3,vertex:g.bind(screen,{},{}),fragment:g.bind(radiance,{},{}),colors:[{view:light}]})

type Compressed='bc5-unorm'|'bc5-snorm'|'bc6h-ufloat'|'bc6h-sfloat'|'bc7-unorm'|'bc7-srgb'
function blocks(format:Compressed,block:number[]){
    const initial=new Uint8Array(imageBytes(format,7,5))
    for(let i=0;i<initial.length;i+=16)initial.set(block,i)
    return g.image(format,{width:7,height:5,format,semantic:'linear',initial})
}
// Two independent BC4 endpoints. A BC7 mode-six block with both endpoints
// set to 128 and zero p-bits encodes neutral gray, including alpha.
const unsignedPair=blocks('bc5-unorm',[255,0,0,0,0,0,0,0,64])
const signedPair=blocks('bc5-snorm',[129,0,0,0,0,0,0,0,127])
const unsignedHDR=blocks('bc6h-ufloat',[]),signedHDR=blocks('bc6h-sfloat',[])
const gray=new Uint8Array(16)
gray[0]=64
for(let i=0;i<8;i++){
    const bit=7+i*7+6
    gray[bit>>>3]=gray[bit>>>3]!|1<<(bit%8)
}
const normalized=blocks('bc7-unorm',[...gray]),encoded=blocks('bc7-srgb',[...gray])
const observed=g.buffer('observed',7*5*3*16)
g.dispatch('decode',g.bind(decodeBlocks,{unsignedPair,signedPair,unsignedHDR,signedHDR,normalized,encoded,
    smooth:'linear-clamp',observed},{}),[7,5,1])
const copy=g.image('copied',{width:7,height:5,format:'bc7-unorm',semantic:'linear'})
g.copy('compressedCopy',normalized,copy)
const program=g.plan({motion:{view:motion,readback:true},luminance:{view:luminance,readback:true},
    distance:{view:distance,readback:true},mask:{view:mask,readback:true},edges:{view:edges,readback:true},
    radiance:{view:light,readback:true},observed:{view:observed,readback:true},copied:{view:copy,readback:true}})

function reject(message:string,fn:()=>unknown){
    try{fn()}catch(e){if(String(e).includes(message))return;throw e}
    throw Error('Accepted invalid pixel format: '+message)
}
function change(name:string,properties:object){
    const doc=JSON.parse(JSON.stringify(program))
    Object.assign(doc.resources.find((r:{name:string})=>r.name===name),properties)
    return validateRenderer(doc)
}
reject('packed initial',()=>g.image('extra',{...size,format:'rg8-unorm',initial:new Uint8Array(19)}))
reject('nonzero image padding',()=>change('coverage',{initial:[0,0,256]}))
reject('initial length',()=>change('bc5-unorm',{initial:Array(15).fill(0)}))
reject('initial length',()=>change('bc6h-sfloat',{initial:Array(17).fill(0)}))
reject('sRGB requires linear',()=>change('bc7-srgb',{semantic:'data'}))
reject('compressed images cannot',()=>change('bc7-unorm',{samples:2}))
reject('incompatible attachment',()=>change('radiance',{format:'bc7-unorm'}))
reject('unsupported storage',()=>change('edges',{format:'bc5-snorm'}))
reject('storage image format',()=>g.bind(fields,{motion:luminance,luminance,distance,mask,edges,coverage,classes},{}))
reject('texel type',()=>g.bind(fields,{motion,luminance,distance,mask,edges,classes,
    coverage:g.image('wrong',{...size,format:'r32-uint'})},{}))
if(false){
    // @ts-expect-error BC6H is floating point and has no sRGB variant.
    g.image('invalid',{...size,format:'bc6h-srgb'})
}
export default program
