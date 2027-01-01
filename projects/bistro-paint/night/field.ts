// Bake directional irradiance at the physical probes with the same key
// and environment that will be used by the runtime lighting passes.
import { Renderer } from "studio/renderer"
import { integrate, bakeBlockers } from "studio/shaders"
import { sceneInputs } from "./geometry.js"
import { lightingFrame } from "./period.js"
import { settings } from "./settings.js"

const g=new Renderer()
const {inputs,maps,textures}=sceneInputs(g)
const openness=g.externalBuffer("openness",settings.openness.bytes)
const frame=lightingFrame(g,g.externalBuffer("frame",14*16),inputs.volumes!,openness)
const fieldOut=g.buffer("fieldOut",settings.stats.probes*48)
const sky=g.externalImage("sky",{width:256,height:128,mips:7,format:"rgba16-float",semantic:"linear"})
const horizon={min:"linear",mag:"linear",mip:"linear",u:"repeat",v:"clamp"} as const
const world=g.externalAcceleration("world")
const blocker=g.buffer("blockerMap",settings.blockerBytes)
g.dispatch("areaVisibility",g.bind(bakeBlockers,{world,lights:inputs.lights!,blocker},{}),
    [Math.ceil(settings.blockerSide/8),Math.ceil(settings.blockerSide/8),6*settings.stats.pointLights])
g.dispatch("integrate",g.bind(integrate,{
    frame,objects:inputs.objects!,vertices:inputs.vertices!,indices:inputs.indices!,materials:inputs.materials!,
    volumes:inputs.volumes!,world,sky,maps,textures,horizon,fieldOut
},{}),[settings.stats.probes,1,1])
export default g.plan({field:{view:fieldOut,readback:true},blocker:{view:blocker,readback:true}})
