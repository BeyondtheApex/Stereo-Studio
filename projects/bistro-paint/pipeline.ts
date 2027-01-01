// Offline Studio Renderer graph. Use the native scene loader, visibility,
// transport and motion buffers. The surface guide, light response, and final
// colour reconstruction are specific to this project.
import { Renderer, type View } from "studio/renderer"
import {
    projectSurface, projectGlaze, tagSurface, tagGlaze, lighting, secondary, reproject, denoise,
    transmit, temporal, finishPaint, collectLight, diffuseLight
} from "studio/shaders"
import { lightingFrame, paintLight, paintSources, glow } from "./period.js"
import { geometryPasses } from "./geometry.js"
import { settings } from "./settings.js"

const g = new Renderer()
const { width, height, stats, debug } = settings
const { frame:camera, objects, vertices, materials, indices, lights, lightGrid, noise, field, volumes,
    maps, textures, base, normal, f0, emission, z, pane, tint, paneZ, list, commands } = geometryPasses(g)
const world = g.externalAcceleration("world")
const openness = g.externalBuffer("openness", settings.openness.bytes)
const frame=lightingFrame(g,camera,volumes,openness)
const lamps=paintSources(g,lightGrid)
const environment = (name: string, width: number, height: number, mips = 1) =>
    g.externalImage(name, { width, height, mips, format:"rgba16-float", semantic:"linear" })
const sky = environment("sky",256,128,7)
const irradiance = environment("irradiance",64,32)
const dfg = environment("dfg",128,128)
const horizon = {min:"linear",mag:"linear",mip:"linear",u:"repeat",v:"clamp"} as const
const bilinear = "linear-clamp" as const
const raster = {width, height, layers:list.length}
const size = {width, height}
const groups = [Math.ceil(width/8), Math.ceil(height/8), 1] as const
const outputs: Record<string, {view:View, readback?:boolean}> = {}
const surface = g.image("surface",{...raster, format:"rgba16-float", semantic:"data"})
const pigment = g.image("pigment",{...raster,format:"rgba8-srgb",semantic:"linear"})
const drawCount = stats.groups[0]+stats.groups[1]
if (stats.materials > 2048 || stats.pointLights > 127) throw Error("Bistro payload exceeds the guide or light grid")
g.draw({
    name:"surfaces", vertex:g.bind(projectSurface,{frame,objects,vertices},{}),
    fragment:g.bind(tagSurface,{sceneZ:z,materials,maps,textures},{}), indices, vertices:stats.vertices, instances:stats.instances,
    mask:list.length > 1 ? (1<<list.length)-1 : 0, drawCount, indirect:g.slice(commands,0,20*drawCount),
    colors:[{view:surface, clear:[0,0,0,-1]},{view:pigment, clear:[0,0,0,0]}]
})
const glaze = g.image("glaze",{...raster,format:"rgba8-unorm",semantic:"data"})
g.draw({
    name:"glaze", vertex:g.bind(projectGlaze,{frame,objects,vertices},{}),
    fragment:g.bind(tagGlaze,{frame,sceneZ:paneZ},{}), indices, vertices:stats.vertices, instances:stats.instances,
    mask:list.length > 1 ? (1<<list.length)-1 : 0, drawCount:stats.groups[3],
    indirect:g.slice(commands,20*(drawCount+stats.groups[2]),20*stats.groups[3]),
    colors:[{view:glaze,clear:[0,0,0,0]}]
})
if (debug) {
    outputs.glaze={view:glaze,readback:true}
    outputs.surface={view:surface, readback:true}
    outputs.pigment={view:pigment, readback:true}
    outputs.depth={view:z, readback:true}
    outputs.diffuse={view:base, readback:true}
}
const image=g.image("image", {...raster, format:"rgba8-unorm", semantic:"display"})
const scene={frame,objects,vertices,indices,materials,lights,lightGrid,maps,textures,world,sky,irradiance,horizon}

for (const [eye,{id}] of list.entries()) {
    const key=(name:string)=>name+"_"+id
    const slice=(view:View<"image">)=>g.slice(view,eye,1)
    const rgba={...size,format:"rgba16-float",semantic:"linear"} as const
    const pair={...size,format:"rg16-float",semantic:"data"} as const
    const mask={...size,format:"r32-uint",semantic:"data"} as const
    const hdr=(name:string)=>g.image(key(name),rgba)
    const historyPort=(name:string,desc:typeof rgba|typeof pair|typeof mask=rgba)=>{
        const prev=g.externalImage("prev_"+key(name),desc)
        const current=g.image(key(name),desc)
        outputs[key(name)]={view:current}
        return {prev,current}
    }
    const guide=historyPort("guide"), masks=historyPort("visibility",mask), extra=historyPort("extra",mask)
    const light=historyPort("history"), gloss=historyPort("glossHistory"), moments=historyPort("moments",pair)
    const resolved=historyPort("resolved")
    const direct=hdr("direct"), noisy=hdr("noisy"), glossy=hdr("glossy")
    const velocity=g.image(key("velocity"),pair), surfaceMotion=g.image(key("surfaceMotion"),pair)
    const deviceZ=g.image(key("deviceZ"),{...size,format:"r32-float",semantic:"data"})
    const reactive=g.image(key("reactive"),{...size,format:"r8-unorm",semantic:"data"})
    const params={eye,lightCount:stats.pointLights}
    const primary={...scene,noise,dfg,linearClamp:bilinear,base:slice(base),normal:slice(normal),
        specular:slice(f0),depth:slice(z)}
    g.dispatch(key("lighting"),g.bind(lighting,{
        ...primary,emission:slice(emission),paneDepth:slice(paneZ),directOut:direct,guides:guide.current,
        surfaceMotion,previousSurface:guide.prev,previousVisibility:masks.prev,previousExtra:extra.prev,
        visibilityOut:masks.current,extraOut:extra.current,velocity,deviceZ,reactive
    },params),groups)
    g.dispatch(key("secondary"),g.bind(secondary,{
        ...primary,field,volumes,indirectOut:noisy,specOut:glossy
    },params),[Math.ceil(width/16)*2,groups[1],1])
    g.dispatch(key("reproject"),g.bind(reproject,{
        frame,direct,noisy,glossy,guide:guide.current,velocity:surfaceMotion,prevGuide:guide.prev,
        prevLight:light.prev,prevGloss:gloss.prev,prevMoments:moments.prev,
        history:light.current,glossHistory:gloss.current,moments:moments.current
    },{}),groups)
    const spatial=hdr("spatial"), radiance=hdr("composite")
    g.dispatch(key("denoise"),g.bind(denoise,{
        frame,direct,guide:guide.current,squares:moments.current,filtered:light.current,
        filteredGloss:gloss.current,albedo:slice(base),spatial
    },{}),groups)
    g.dispatch(key("transmit"),g.bind(transmit,{
        ...scene,field,volumes,depth:slice(z),pane:slice(pane),tint:slice(tint),paneDepth:slice(paneZ),
        background:spatial,throughGlass:radiance
    },params),groups)

    // Apply the same continuous response in both eyes, before temporal
    // reconstruction, so the fine painted edges travel with the surfaces.
    const painted=hdr("paint")
    g.dispatch(key("paintLight"),g.bind(paintLight,{
        frame,surface:slice(surface),albedo:slice(base),reflectance:slice(f0),radiance,direct,
        glassZ:slice(paneZ),sceneZ:slice(z),emit:slice(emission),painted,volumes,openness,pigment:slice(pigment),
        detailNormal:slice(normal),glaze:slice(glaze),localLights:lights,opaqueRadiance:spatial,...lamps
    },params),groups)
    g.dispatch(key("temporal"),g.bind(temporal,{
        frame,direct,guide:guide.current,velocity,prevGuide:guide.prev,prevColor:resolved.prev,
        current:painted,bilinear,resolved:resolved.current
    },{}),groups)
    const small={...rgba,width:Math.ceil(width/4),height:Math.ceil(height/4)}
    const tiles=[Math.ceil(small.width/8),Math.ceil(small.height/8),1] as const
    const maskLight=g.image(key("sources"),small)
    const wide=g.image(key("horizontal"),small)
    const halo=g.image(key("halo"),small)
    g.dispatch(key("collectLight"),g.bind(collectLight,{sources:slice(emission),mask:maskLight},{}),tiles)
    g.dispatch(key("spreadX"),g.bind(diffuseLight,{inputLight:maskLight,linearClamp:bilinear,spread:wide},{horizontal:1}),tiles)
    g.dispatch(key("spreadY"),g.bind(diffuseLight,{inputLight:wide,linearClamp:bilinear,spread:halo},{horizontal:0}),tiles)
    const spread=glow(g,key("glow"),maskLight,halo,{frame,depth:slice(z),lights,lamps,params})
    g.dispatch(key("display"),g.bind(finishPaint,{
        resolved:resolved.current,halo:spread,linearClamp:bilinear,display:slice(image)
    },{}),groups)
    if (debug) {
        outputs[key("painted")]={view:painted,readback:true}
        outputs[key("composite")]={view:radiance,readback:true}
        outputs[key("direct")]={view:direct,readback:true}
    }
}
export default g.plan({image:{view:image,readback:true},...outputs},settings.diagnostics)
