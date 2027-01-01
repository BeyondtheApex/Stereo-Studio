import type { Renderer, View } from "studio/renderer"
export { paintLight } from "studio/shaders"

// Daylight uses the native camera stream without a copy or a GPU pass.
export function lightingFrame(_g:Renderer, frame:View<"buffer">, _volumes:View<"buffer">, _openness:View<"buffer">) {
    return frame
}

export function paintSources(_g:Renderer, _lightGrid:View<"buffer">) {
    return {}
}

export function glow(_g:Renderer, _name:string, _mask:View<"image">, halo:View<"image">, _inputs:unknown) {
    return halo
}
