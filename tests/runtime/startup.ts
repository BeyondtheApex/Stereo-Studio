// Reuse the existing studio program. Only the startup settings vary.
import studio from '../../authoring/studio.js'
import {withRuntime} from '../../authoring/sdk.js'

export const configureStartup=(program:typeof studio)=>withRuntime(program,{
    base:{clock:{physicsHz:120,displayHz:90,startSeconds:.125}},
    presets:[
        {name:'fixed',settings:{simulation:'fixed',clock:{physicsHz:60,displayHz:30}}},
        {name:'dynamic',settings:{simulation:'auto',clock:{displayHz:144,startSeconds:0}}},
        {name:'inherit',settings:{}},
        {name:'live',settings:{simulation:'realtime'}},
        {name:'standard',settings:{clock:{startSeconds:0}}}
    ],
    defaultPreset:'fixed'
})
export default configureStartup(studio)
