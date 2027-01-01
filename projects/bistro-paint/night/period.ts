import { type Renderer, type View } from "studio/renderer"
import { setMoon, nightGlow } from "studio/shaders"
import { settings } from "./settings.js"
export { nightPaint as paintLight } from "studio/shaders"

// One bordered cube per source, eight packed blocker distances per texel.
export function paintSources(g:Renderer, lampCells:View<"buffer">) {
    return {lampCells, blocker:g.externalBuffer("blocker",settings.blockerBytes)}
}

type Mist = {frame:View<"buffer">, depth:View<"image">, lights:View<"buffer">,
             lamps:{blocker:View<"buffer">}, params:{eye:number,lightCount:number}}
export function glow(g:Renderer, name:string, mask:View<"image">, halo:View<"image">, inputs:Mist) {
    const width=Math.ceil(settings.width/4), height=Math.ceil(settings.height/4)
    const output=g.image(name,{width,height,format:"rgba16-float",semantic:"linear"})
    const {frame,depth,lights,lamps,params}=inputs
    g.dispatch(name,g.bind(nightGlow,{mask,halo,frame,depth,lights,blocker:lamps.blocker,
                                      linearClamp:"linear-clamp",output},params),
               [Math.ceil(width/8),Math.ceil(height/8),1])
    return output
}

// The geometry pass consumes the unmodified camera. Keep all motion, eye
// and projection data identical in the two modes, replacing only the key.
export function lightingFrame(g:Renderer, camera:View<"buffer">, volumes:View<"buffer">, openness:View<"buffer">) {
    const count=6+8*settings.views.length
    // Preserve the native prefix. One additional row contains the common
    // sky exposure at the midpoint of the eye pair for the paint pass.
    const frame=g.buffer("moonFrame",16*(count+1))
    const [x,y,z,power]=settings.moon
    g.dispatch("moon",g.bind(setMoon,{camera,frame,volumes,openness},{x,y,z,power,count}),[1,1,1])
    return frame
}
