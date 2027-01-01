// All variants share the same actors, stereo presentation and source lenses.
// Only schedules, output geometry and the optional shutter differ.
import {scene,type OutputPlan,type RenderPipeline,asset,schedule,rotary} from '../../authoring/sdk.js'
import {studio} from '../../authoring/studio.js'

const variant=asset('case',text=>text.trim())
if(!['timed','integrate','reference','freeze'].includes(variant))throw new Error('Unknown camera case')
const timed=variant==='timed'||variant==='integrate'
const freeze=variant==='freeze'
const head:RenderPipeline={
    name:'head',grouping:'auto',
    views:[{name:'left',source:'scene',sourceIndex:0},{name:'right',source:'scene',sourceIndex:1}],
    outputs:[{name:'screen',stage:'display'},{name:'color',stage:'linear'}]
}
const outputs:OutputPlan={
    version:1,pipelines:[head],
    targets:[{name:'display',kind:'offscreen',format:'rgba8-unorm',color:'display-srgb',layers:2}],
    bindings:head.views.map(({name},targetLayer)=>({
        pipeline:'head',view:name,output:'screen',target:'display',targetLayer,conversion:'identity'
    }))
}
const lens=(name:string,yaw:number,clock?:RenderPipeline['schedule'])=>{
    const p:RenderPipeline={name,grouping:'auto',samples:1,
        views:[{name:'lens',source:'camera',camera:{yaw}}],
        outputs:[{name:'color',stage:'linear'}]}
    if(clock)p.schedule=clock
    outputs.pipelines.push(p)
}
const file=(pipeline:string,name:string,scale=false)=>{
    outputs.targets.push({name,kind:'encoder',format:'rgba16-float',color:'linear-srgb',layers:1,
        ...(scale?{width:160,height:90}:{})})
    outputs.bindings.push({pipeline,view:'lens',output:'color',target:name,conversion:scale?'scale':'identity'})
}
const clock=(frequencyHz:number):RenderPipeline['schedule']=>({clock:'fixed',snapshot:'current',frequencyHz})
lens('slow',.47,timed?clock(15):freeze?{clock:'event',snapshot:'frozen',event:'capture'}:undefined)
lens('fast',-.31,timed?clock(24):freeze?{clock:'progressive',snapshot:'frozen',event:'capture',budgetUs:50}:undefined)
file('slow','archive')
file('fast','closeup')
if(timed){
    file('slow','duplicate')
    file('fast','thumbnail',true)
    outputs.targets.push({name:'stereo',kind:'encoder',format:'rgba16-float',color:'linear-srgb',layers:2})
    head.views.forEach(({name},targetLayer)=>outputs.bindings.push({
        pipeline:'head',view:name,output:'color',target:'stereo',targetLayer,conversion:'identity'
    }))
}else{
    lens('current',.47)
    file('current','now')
    file('slow','shared-still')
}
export default scene({...studio,outputs,...(variant==='integrate'?
    {sequence:schedule({shutter:rotary(90,180,3,'triangle')})}:{})})
