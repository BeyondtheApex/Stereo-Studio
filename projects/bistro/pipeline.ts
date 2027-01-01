import {Renderer,type View} from 'studio/renderer'
import {lighting,secondary,audit,transmit,reproject,denoise,temporal,bright,finish} from 'studio/shaders'
import {settings} from './settings.js'
import {lens} from './views.js'
import {upscale} from './fsr.js'
import {geometryPasses} from './geometry.js'

const g=new Renderer()
const {fsr,width,height,debug,stats}=settings
const {frame,objects,vertices,materials,indices,lights,lightGrid,noise,field,volumes,maps,textures,base,normal,
    original,f0,emission,z,pane,tint,paneZ,list,commands}=geometryPasses(g)
const world=g.externalAcceleration('world')
const env=(name:string,width:number,height:number,mips=1)=>g.externalImage(name,{
    width,height,mips,format:'rgba16-float',semantic:'linear'})
const sky=env('sky',256,128,7),irradiance=env('irradiance',64,32),dfg=env('dfg',128,128)
const horizon={min:'linear',mag:'linear',mip:'linear',u:'repeat',v:'clamp'} as const
const bilinear='linear-clamp' as const
const groups=(w:number,h:number)=>[Math.ceil(w/8),Math.ceil(h/8),1] as const
const size={width,height}
const target={width:fsr?width*1.5:width,height:fsr?height*1.5:height}
const grid=groups(width,height)
const outputs:Record<string,{view:View,readback?:boolean}>={}
if(debug)for(const [name,view] of Object.entries({base:original!,diffuse:base,normal,specular:f0,depth:z,glass:tint,commands}))
    outputs[name]={view,readback:true}

const eyes=list.map(({id},eye)=>{
    const key=(name:string)=>name+'_'+id
    const at=(view:View<'image'>)=>g.slice(view,eye,1)
    const rgba={...size,format:'rgba16-float',semantic:'linear'} as const
    const hdr=(name:string)=>g.image(key(name),rgba)
    const previous=(name:string)=>g.externalImage('prev_'+key(name),rgba)
    const direct=hdr('direct'),noisy=hdr('noisy'),glossy=hdr('glossy'),guide=hdr('guide')
    const velocity=g.image(key('velocity'),{...size,format:'rg16-float',semantic:'data'})
    const surfaceMotion=g.image(key('surfaceMotion'),{...size,format:'rg16-float',semantic:'data'})
    const deviceZ=g.image(key('deviceZ'),{...size,format:'r32-float',semantic:'data'})
    const reactive=g.image(key('reactive'),{...size,format:'r8-unorm',semantic:'data'})
    if(stats.importedLights!==96||stats.pointLights>127)
        throw Error('Expected 96 glTF lights and at most 31 optional emitters')
    const maskDesc={...size,format:'r32-uint',semantic:'data'} as const
    const masks=(name:string)=>({
        prev:g.externalImage('prev_'+key(name),maskDesc),current:g.image(key(name),maskDesc)
    })
    const vis=masks('visibility'),extra=masks('extra')
    const prevGuide=previous('guide')
    g.dispatch(key('lighting'),g.bind(lighting,{
        frame,objects,vertices,indices,materials,lights,lightGrid,noise,maps,textures,world,sky,irradiance,dfg,horizon,linearClamp:bilinear,
        base:at(base),normal:at(normal),specular:at(f0),emission:at(emission),depth:at(z),
        paneDepth:at(paneZ),directOut:direct,guides:guide,surfaceMotion,
        previousSurface:prevGuide,previousVisibility:vis.prev,previousExtra:extra.prev,
        visibilityOut:vis.current,extraOut:extra.current,velocity,deviceZ,reactive},{eye,lightCount:stats.pointLights}),grid)
    g.dispatch(key('secondary'),g.bind(secondary,{
        field,volumes,frame,objects,vertices,indices,materials,lights,lightGrid,noise,maps,textures,world,sky,irradiance,dfg,horizon,linearClamp:bilinear,
        base:at(base),normal:at(normal),specular:at(f0),depth:at(z),indirectOut:noisy,specOut:glossy
    },{eye,lightCount:stats.pointLights}),groups(Math.ceil(width/16)*16,height))
    if(debug){
        const primaryHits=g.buffer(key('primary'),width*height*8)
        g.dispatch(key('audit'),g.bind(audit,{objects,vertices,indices,frame,materials,maps,textures,world,primaryHits},
            {eye,lightCount:stats.pointLights}),grid)
        outputs[key('primary')]={view:primaryHits,readback:true}
    }
    const history=hdr('history'),spatial=hdr('spatial')
    const prevLight=previous('history')
    const pair={...size,format:'rg16-float',semantic:'data'} as const
    const moments=g.image(key('moments'),pair)
    const prevMoments=g.externalImage('prev_'+key('moments'),pair)
    const glossHistory=hdr('glossHistory'),prevGloss=previous('glossHistory')
    g.dispatch(key('reproject'),g.bind(reproject,{frame,direct,noisy,guide,velocity:surfaceMotion,prevGuide,prevLight,glossy,prevGloss,prevMoments,history,glossHistory,moments},{}),grid)
    g.dispatch(key('denoise'),g.bind(denoise,{frame,direct,guide,squares:moments,filtered:history,filteredGloss:glossHistory,albedo:at(base),spatial},{}),grid)
    const composite=hdr('composite')
    g.dispatch(key('transmit'),g.bind(transmit,{
        field,volumes,frame,objects,vertices,indices,materials,lights,lightGrid,maps,textures,world,sky,irradiance,horizon,
        depth:at(z),pane:at(pane),tint:at(tint),paneDepth:at(paneZ),background:spatial,throughGlass:composite
    },{eye,lightCount:stats.pointLights}),grid)
    // Host readbacks and device publications are distinct plan outputs.
    // Alias the same view so captures cannot change the history port contract.
    outputs[key('visibility')]={view:vis.current}
    outputs[key('extra')]={view:extra.current}
    outputs[key('moments')]={view:moments}
    if(debug){
        outputs[key('cacheStats')]={view:extra.current,readback:true}
        outputs[key('momentStats')]={view:moments,readback:true}
    }
    outputs[key('guide')]={view:guide}
    outputs[key('history')]={view:history}
    outputs[key('glossHistory')]={view:glossHistory}
    if(debug)for(const [name,view] of Object.entries({direct,noisy,glossy,spatial,composite,velocity,deviceZ,reactive}))
        outputs[key(name)]={view,readback:true}
    if(fsr)return {id,key,source:{color:composite,depth:deviceZ,motion:velocity,reactive}}
    const resolved=hdr('resolved'),prevColor=previous('resolved')
    g.dispatch(key('temporal'),g.bind(temporal,{frame,direct,guide,velocity,prevGuide,prevColor,current:composite,bilinear,resolved},{}),grid)
    outputs[key('resolved')]={view:resolved}
    return {id,key,resolved}
})
// Keep external passes adjacent so independent eyes share one queue handover.
const upscaled=eyes.map(({id,key,source,resolved})=>{
    const color=source?upscale(g,source,target,{...lens,phases:18},id):resolved!
    if(debug)outputs[key('hdr')]={view:color,readback:true}
    return {id,key,color}
})
const image=g.image('image',{...target,layers:list.length,format:'rgba8-unorm',semantic:'display'})
for(const [eye,{key,color}] of upscaled.entries()){
    const w=Math.ceil(target.width/4),h=Math.ceil(target.height/4)
    const glow=g.image(key('glow'),{width:w,height:h,format:'rgba16-float',semantic:'linear'})
    g.dispatch(key('bright'),g.bind(bright,{color,bilinear,down:glow},{}),groups(w,h))
    g.dispatch(key('display'),g.bind(finish,{frame,color,glow,bilinear,display:g.slice(image,eye,1)},{}),groups(target.width,target.height))
}
// Capture features are independent of extra G-buffer readback outputs.
export default g.plan({image:{view:image,readback:true},...outputs},settings.diagnostics)
