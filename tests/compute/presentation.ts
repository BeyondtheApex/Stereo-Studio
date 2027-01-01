// Reuse the physics-to-geometry regression. No new assets or scene setup.
import base from './physical.js'
import {asset,samplePhysics,sources,temporalKernel,withPresentation} from '../../authoring/sdk.js'
import {ease,rigidOnly,water} from './kernels/programs.js'

const {mode,threads}=asset('settings',text=>JSON.parse(text) as {threads?:number;mode:'default'|'ease'|'off'|'rigid'|'fluid'})
function plan(){
    if(mode==='off')return {}
    if(mode==='default')return {transform:samplePhysics({threads})}
    if(mode==='ease')return {transform:temporalKernel({
        name:'easeIn',program:ease,params:{power:2},
        streams:{rigid:sources.rigid,deformable:sources.deformable,fluid:sources.fluid}
    })}
    if(mode==='fluid')return {transform:temporalKernel({
        name:'water',program:water,streams:{particles:sources.fluid}
    })}
    if(mode!=='rigid')throw Error('Unknown presentation test mode')
    return {transform:temporalKernel({
        name:'rigidOnly',program:rigidOnly,streams:{poses:{...sources.rigid,headerRecords:2}}
    })}
}
export default withPresentation(base,plan())
