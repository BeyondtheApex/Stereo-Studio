// Optional concrete templates. Include shaders/standard/shaders.json in the
// project's shader manifest when importing this module. The other standard
// modules work without these particular entry points.
import {guides,type Template} from './materials.js'
import {transformMesh,depthCoverage,unlitColor,unlitGuides,unlitId,
        litColor,litGuides,litId} from 'studio/shaders'

export const meshVertex:Template['vertex']=(g,input)=>g.bind(transformMesh,input,{})
const stock={depthCoverage,unlitColor,unlitGuides,unlitId,litColor,litGuides,litId}
type Compatible={[K in keyof typeof stock]:Omit<typeof stock[K],'module'|'entry'>&{module:string;entry:string}}

/** Share reflected inputs and variant selection. An alternative response
 * must expose the same stages, data types and coverage bindings. */
export function surfaceTemplates(entries:Compatible,suffix:string){
    const {depthCoverage,unlitColor,unlitGuides,unlitId,litColor,litGuides,litId}=entries
    const coverage:NonNullable<Template['depth']>=(g,{materials,baseMap,materialSampler})=>
        g.bind(depthCoverage,{materials,baseMap,materialSampler},{})
    const unlit:Template={
        name:'unlit'+suffix,vertex:meshVertex,depth:coverage,variants:[
            {channels:[],shade:(g,{materials,baseMap,materialSampler})=>
                g.bind(unlitColor,{materials,baseMap,materialSampler},{})},
            {channels:['id'],shade:(g,{materials,baseMap,materialSampler})=>
                g.bind(unlitId,{materials,baseMap,materialSampler},{})},
            {channels:guides,shade:(g,{materials,baseMap,normalMap,packedMap,materialSampler})=>
                g.bind(unlitGuides,{materials,baseMap,normalMap,packedMap,materialSampler},{})}
        ]
    }
    const metallicRoughness:Template={
        name:'metallicRoughness'+suffix,vertex:meshVertex,depth:coverage,variants:[
            {channels:[],shade:(g,input)=>g.bind(litColor,input,{})},
            {channels:['id'],shade:(g,input)=>g.bind(litId,input,{})},
            {channels:guides,shade:(g,input)=>g.bind(litGuides,input,{})}
        ]
    }
    return {coverage,unlit,metallicRoughness}
}
export const {coverage,unlit,metallicRoughness}=surfaceTemplates(stock,'')
