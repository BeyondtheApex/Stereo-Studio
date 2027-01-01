// Opt in with shaders/standard/indexed/runtime.json. Every material has
// one initialized base image. Unused capacity is never indexed.
import * as shader from 'studio/shaders'
import type {RenderTextureTable,Renderer} from '../renderer.js'
import {check} from './records.js'
import type {Material,Maps} from './materials.js'
import {table,surface,lighting,pageVariants,selectPages} from './pages.js'

export function bindless(materials:readonly Material[],options:Readonly<RenderTextureTable>):readonly Material[]{
    const active=materials.length
    const n=options.variable??options.capacity
    check(Number.isInteger(options.capacity)&&options.capacity<=4096&&Number.isInteger(n)&&active>0&&
        active<=n&&n<=options.capacity&&(active===n||options.partial===true),'Invalid runtime material table')
    const layout={...options}
    const page=(g:Renderer,m:Maps)=>{
        check(m.baseTable?.length===active,'Runtime material count mismatch')
        return g.table(m.baseTable,layout)
    }
    const variants=pageVariants(active,{
        depth:(g,m)=>g.bind(shader.runtimeDepth,{...table(m),baseTable:page(g,m)},{active}),
        color:(g,m)=>g.bind(shader.runtimeColor,{...table(m),baseTable:page(g,m)},{active}),
        id:(g,m)=>g.bind(shader.runtimeId,{...table(m),baseTable:page(g,m)},{active}),
        guides:(g,m)=>g.bind(shader.runtimeGuides,{...surface(m),baseTable:page(g,m)},{active}),
        litColor:(g,m)=>g.bind(shader.runtimeLitColor,{...lighting(m),baseTable:page(g,m)},{active}),
        litId:(g,m)=>g.bind(shader.runtimeLitId,{...lighting(m),baseTable:page(g,m)},{active}),
        litGuides:(g,m)=>g.bind(shader.runtimeLitGuides,{...lighting(m),baseTable:page(g,m)},{active})
    },'Runtime')
    return selectPages(materials,variants)
}
