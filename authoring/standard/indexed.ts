// Opt in with shaders/standard/indexed/shaders.json. Choosing "direct"
// keeps the scalar descriptors and requires no device indexing features.
import * as shader from 'studio/shaders'
import {check} from './records.js'
import type {Material} from './materials.js'
import {table,surface,lighting,pageVariants,selectPages} from './pages.js'

const small={
    depth:shader.tableDepth16,color:shader.tableColor16,id:shader.tableId16,guides:shader.tableGuides16,
    litColor:shader.tableLitColor16,litId:shader.tableLitId16,litGuides:shader.tableLitGuides16
}
const wide={
    depth:shader.tableDepth256,color:shader.tableColor256,id:shader.tableId256,guides:shader.tableGuides256,
    litColor:shader.tableLitColor256,litId:shader.tableLitId256,litGuides:shader.tableLitGuides256
}

function templates(entries:typeof small|typeof wide){
    const size=entries.color.ports.baseTable.count
    check(Object.values(entries).every(e=>e.ports.baseTable.count===size),'Incompatible table variants')
    return pageVariants(size,{
        depth:(g,m)=>g.bind(entries.depth,table(m),{}),
        color:(g,m)=>g.bind(entries.color,table(m),{}),
        id:(g,m)=>g.bind(entries.id,table(m),{}),
        guides:(g,m)=>g.bind(entries.guides,surface(m),{}),
        litColor:(g,m)=>g.bind(entries.litColor,lighting(m),{}),
        litId:(g,m)=>g.bind(entries.litId,lighting(m),{}),
        litGuides:(g,m)=>g.bind(entries.litGuides,lighting(m),{})
    })
}
const variants={small:templates(small),wide:templates(wide)}
export type Strategy='direct'|keyof typeof variants
/** Preserve custom entries. The material row and base texture slot share
 * the same index. A batch may only address its own fixed descriptor page. */
export function indexed(materials:readonly Material[],strategy:Strategy):readonly Material[]{
    if(strategy==='direct')return materials
    const table=variants[strategy]
    check(table,'Unknown descriptor strategy')
    return selectPages(materials,table)
}
