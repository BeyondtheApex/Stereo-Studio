// Include shaders/standard/visibility/shaders.json to opt into GPU culling.
import {check,uint} from './records.js'
import {meshVertex} from './templates.js'
import type {Batch,Template} from './materials.js'
import type {Selector} from './forward.js'
import {classifyBounds,localVisibility,visibleCommand,scatterVisibility,transformVisible} from 'studio/shaders'

/** Active rows are a prefix of this batch. Capacity is the maximum number
 * of surviving rows, not a truncation policy. Overflow cancels the batch. */
export interface Limits {
    active?:number
    capacity?:number
    /** Force or prohibit the fused kernel. By default use it if both the
     * active prefix and output capacity fit in 128 lanes of four rows. */
    singleGroup?:boolean
}
/** Return false to draw the unmodified batch, e.g. for low vertex counts. */
export type Budget=(batch:Batch,name:string)=>Limits|false
export const visibleMesh:NonNullable<Template['visibleVertex']>=(g,input)=>g.bind(transformVisible,input,{})

/** One stable, ordered GPU list per batch and independent view family.
 * The renderer checks the resulting indirect draw before executing it. */
export function visibility(limits?:Budget):Selector{
    return (g,name,scene,b,views)=>{
        const options=limits?.(b,name)
        if(options===false)return
        const {bounds,instances}=scene
        check(bounds,'GPU visibility requires object bounds')
        const template=b.material.template
        const vertex=template.visibleVertex??(template.vertex===meshVertex?visibleMesh:undefined)
        check(vertex,'Missing visible vertex variant '+template.name)
        const count=uint(options?.active??b.instances,'active')
        const capacity=uint(options?.capacity??b.instances,'capacity')
        check(count<=b.instances&&capacity>0&&capacity<=b.instances,'Invalid visibility budget '+name)
        const masks=g.buffer(name+'.masks',4*Math.max(count,1))
        const visible=g.buffer(name+'.list',8*capacity)
        const status=g.buffer(name+'.status',4)
        const command=g.buffer(name+'.command',b.indices?20:16)
        const input={bounds,instances,views:views.table,masks}
        const classify={count,viewCount:views.layers,firstInstance:b.firstInstance}
        const draw={capacity,first:b.firstVertex,offset:b.vertexOffset,indexed:b.indices?1:0}
        const rows=Math.max(count,capacity)
        if(options?.singleGroup??(rows<=512)){
            check(rows<=512,'Visibility does not fit in one group '+name)
            g.dispatch(name+'.local',g.bind(localVisibility,{...input,command,visible,status},
                {...classify,...draw,vertices:b.vertices}),[1,1,1])
        }else{
            const groups=Math.max(1,Math.ceil(count/64))
            const blocks=g.buffer(name+'.blocks',16*groups)
            g.dispatch(name+'.classify',g.bind(classifyBounds,{...input,blocks},classify),[groups,1,1])
            g.dispatch(name+'.scan',g.bind(visibleCommand,{blocks,command,status},
                {...draw,groups,count:b.vertices}),[1,1,1])
            g.elements(name+'.scatter',g.bind(scatterVisibility,{masks,blocks,command,visible},
                {count,capacity,firstInstance:b.firstInstance,pad:0}),rows)
        }
        const entry=vertex(g,{geometry:b.geometry,previousGeometry:b.previousGeometry,instances,views:views.table,visible})
        return {name,visible,status,command,masks,capacity,vertex:entry}
    }
}
