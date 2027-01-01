import {
    keyframes,propertyId,contractVersion,runtimeDefaults,runtimeClockInfo,type ClockRequest,type RuntimeSettings,
    type Target,type Value,type OutputPlan,type LogicalView,type HandKey,type Output
} from '../../authoring/sdk.js'

runtimeDefaults satisfies RuntimeSettings
runtimeDefaults.clock satisfies Required<ClockRequest>
runtimeClockInfo satisfies Record<keyof ClockRequest,{minimum:number,maximum:number,unit:string,option:string}>
// @ts-expect-error generated defaults are readonly to TS authors
runtimeDefaults.clock.displayHz=24

export function bind<K extends Target>(target:K,value:Value<NoInfer<K>>) {
    return {id:propertyId(target),target,value}
}
const stereo=[
    {name:'left',source:'scene',sourceIndex:0},
    {name:'right',source:'scene',sourceIndex:1},
] satisfies LogicalView[]
export const projection={
    version:1,
    pipelines:[
        {name:'screen',views:stereo,grouping:'strict',groups:[{views:['right','left']}],
            outputs:[{name:'image',stage:'display'}]},
        {name:'extra',views:[{name:'center',source:'camera',camera:{pivot:[0,.5,0],fov:53}}],
            grouping:'disabled',outputs:[{name:'float',stage:'linear'}]},
    ],
    targets:[{name:'file',kind:'offscreen',format:'rgba16-float',color:'linear-srgb',layers:1}],
    bindings:[{pipeline:'extra',view:'center',output:'float',target:'file',conversion:'identity'}]
} satisfies OutputPlan

const target=bind('camera.pivot',[1,2,3])
const id:1001=target.id
const event=bind('actor.grip',true)
const grip:boolean=event.value
const ver:1=contractVersion.major
export const check={id,grip,ver}
export const animated=keyframes('actor.rightRotation',[{t:0,value:[0,0,0,1]}])
// @ts-expect-error numeric scalar does not describe a grip button
bind('actor.grip',1)
// @ts-expect-error homogeneous 3-vector is required
bind('camera.pivot',[1,2])
// @ts-expect-error name must exist in the declared property set
bind('light.powerful',.5)
// @ts-expect-error symbols remain case sensitive
export const wrong:LogicalView={source:'XR',name:'left'}
// @ts-expect-error unknown contract major
export const newer:OutputPlan={...projection,version:2}
// @ts-expect-error hand pose requires three coordinates
export const badKey:HandKey={t:0,position:[0,0],grip:false}
// @ts-expect-error only declared bit depths are accepted
export const invalid:Output['bits']=13
// @ts-expect-error booleans require step interpolation
keyframes('actor.leftGripHold',[{t:0,value:false,ease:'linear'}])

import {withRuntime} from '../../authoring/sdk.js'
// @ts-expect-error the selected preset must be declared by the program
withRuntime({} as never,{presets:[{name:'fixed',settings:{}}],defaultPreset:'typo'})
withRuntime({} as never,{base:{clock:{endSeconds:10}}})
// @ts-expect-error a duration string is not a transport timestamp
withRuntime({} as never,{base:{clock:{endSeconds:'10s'}}})
// @ts-expect-error string rates are not accepted
withRuntime({} as never,{base:{clock:{physicsHz:'120'}}})
// @ts-expect-error scheduling modes are defined by the startup contract
withRuntime({} as never,{presets:[{name:'selected',settings:{simulation:'unknown'}}],defaultPreset:'selected'})

import type {WorldInput, WorldShape, DriveInput} from '../../authoring/sdk.js'
const shape={kind:'mesh',vertices:[[1,2,3],[3,4,5],[2,1,5]],indices:[0,1,2]} satisfies WorldShape
export const stage={version:1,instances:[{name:'plane',center:[1,2,3],geometry:shape,
    paint:{rgb:[1,2,3],finish:'metal',roughness:.1}}],physics:{},forces:[]} satisfies WorldInput
// @ts-expect-error each vertex has three coordinates
export const badMesh:WorldShape={kind:'mesh',vertices:[[1,2]],indices:[0,1,2]}
// @ts-expect-error a box requires size
export const badShape:WorldShape={kind:'box',radii:[1,1,1]}
// @ts-expect-error a user-visible clock name cannot select the presentation loop
export const badClock:DriveInput['clock']='presentation'
