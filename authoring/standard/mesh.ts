// Optional adapter from standard visibility to a bounded mesh or task grid.
// Include shaders/standard/mesh/shaders.json alongside the surface manifest.
import {meshCommand} from 'studio/shaders'
import type {Renderer} from '../renderer.js'
import type {Selection} from './forward.js'
import {check,uint} from './records.js'

export function visibleGroups(g:Renderer,name:string,selection:Selection,rows:number){
    const {capacity,command}=selection
    check(uint(rows,'rows')&&uint(capacity,'capacity')&&(command.count===20||command.count===16),
        'Invalid group packing '+name)
    const indirect=g.buffer(name+'.grid',12)
    g.dispatch(name,g.bind(meshCommand,{visibleDraw:command,grid:indirect},{rows}),[1,1,1])
    return {indirect,groups:[Math.ceil(capacity/rows),1,1] as const}
}
