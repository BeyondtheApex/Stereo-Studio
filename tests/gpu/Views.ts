// One existing scene, one graph and one world snapshot. The test runner
// supplies a case name at authoring time. The player needs only the baked IR.
import {studio} from '../../authoring/studio.js'
import {scene,type OutputPlan,type RenderPipeline,type LogicalView,type OutputBinding,
        type OutputTarget,asset} from '../../authoring/sdk.js'

const variant=asset('case',text=>text.trim())
const supported=['mirror','tripod','xr-mirror','xr-tripod','split','odd','reorder','reversed','native','extra','mono','different','sensor','encoder',
    'window-left','window-tripod','window-pair','scheduled-left','scheduled-tripod','shutter-left','shutter-tripod','camera-only','camera-fixed','camera-progressive','camera-event','camera-sustained',
    'camera-auto','camera-disabled','camera-strict']
if(!supported.includes(variant))throw new Error('Unknown GPU test case '+variant)
const scheduled=variant.startsWith('scheduled-')
const windowOnly=scheduled||variant.startsWith('window-')||variant.startsWith('shutter-')
const cameraOnly=variant.startsWith('camera-')
const multiLens=['camera-auto','camera-disabled','camera-strict'].includes(variant)
const xrRecord=variant.startsWith('xr-')
const withCamera=xrRecord||scheduled||cameraOnly||variant==='encoder'||variant.startsWith('shutter-')
const offscreen=windowOnly||cameraOnly||['native','extra','mono','sensor','encoder'].includes(variant)
const split=['split','odd'].includes(variant)
const camera=variant!=='native'
const head=variant!=='mono'&&variant!=='sensor'
const views:LogicalView[]=['left','right'].map((name,sourceIndex)=>({
    name,sourceIndex,source:offscreen?'scene':'xr'
}))
const pipeline=(name:string,views:LogicalView[]):RenderPipeline=>({
    name,views,grouping:'auto',outputs:[{name:'image',stage:'display'}]
})
const pipelines:RenderPipeline[]=[]
const targets:OutputTarget[]=[]
const bindings:OutputBinding[]=[]
const bind=(pipeline:string,view:string,target:string,targetLayer=0,conversion:OutputBinding['conversion']='identity')=>
    bindings.push({pipeline,output:'image',view,target,targetLayer,conversion})

if(head){
    if(split)pipelines.push(pipeline('head',[views[0]!]),pipeline('second',[views[1]!]))
    else{
        const pair=pipeline('head',variant==='reversed'?[...views].reverse():views)
        if(variant==='reorder'){
            pair.grouping='strict'
            pair.groups=[{views:['right','left']}]
        }
        if(withCamera)pair.outputs.push({name:'color',stage:'linear'})
        pipelines.push(pair)
    }
}
if(camera){
    const tripod=pipeline('tripod',[{name:'center',source:'camera',camera:{yaw:0.47}}])
    if(multiLens){
        tripod.samples=4
        tripod.grouping=variant==='camera-strict'?'strict':variant==='camera-disabled'?'disabled':'auto'
        tripod.views=tripod.grouping==='strict'?[...views,...tripod.views]:[...views]
        if(tripod.grouping==='strict')tripod.groups=[{views:['right','left']},{views:['center']}]
    }
    if(split)tripod.after=['head','second']
    if(variant==='odd')tripod.views.push({name:'b',source:'scene',sourceIndex:0},{name:'c',source:'scene',sourceIndex:1})
    if(variant==='different'){tripod.width=192;tripod.height=108;tripod.samples=4}
    if(variant==='sensor')tripod.outputs=[{name:'hdr',stage:'linear'},{name:'z',stage:'depth'}]
    if(cameraOnly)tripod.outputs=[{name:'color',stage:'linear'}]
    else if(withCamera&&!scheduled)tripod.outputs.push({name:'color',stage:'linear'})
    if(variant==='camera-fixed')tripod.schedule={clock:'fixed',snapshot:'current',frequencyHz:15}
    if(variant==='camera-progressive'||variant==='camera-sustained')
        tripod.schedule={clock:'progressive',snapshot:'frozen',event:'capture',budgetUs:variant==='camera-sustained'?400:25}
    if(variant==='camera-event')tripod.schedule={clock:'event',snapshot:'frozen',event:'capture'}
    pipelines.push(tripod)
    // Keep the switchable display independent of shutter timing. A separate
    // single-lens camera can be frozen even when the window consumes tripod.
    if(scheduled){
        const camera=pipeline('still',[{name:'center',source:'camera',camera:{yaw:-0.31}}])
        camera.outputs=[{name:'color',stage:'linear'}]
        camera.schedule={clock:'progressive',snapshot:'frozen',event:'capture',budgetUs:50}
        pipelines.push(camera)
    }
}
if(!offscreen){
    targets.push({name:'projection',kind:'xr',format:'negotiated',color:'display-srgb',layers:2},
                 {name:'desktop',kind:'window',format:'negotiated',color:'display-srgb',layers:1})
}
if(head){
    targets.push({name:'pair',kind:'offscreen',format:'rgba8-unorm',color:'display-srgb',layers:2})
    views.forEach((view,i)=>{
        const pipeline=split&&i===1?'second':'head'
        if(!offscreen)bind(pipeline,view.name,'projection',i,'present')
        bind(pipeline,view.name,'pair',i)
    })
}
if(variant==='sensor'){
    targets.push({name:'sensor',kind:'offscreen',format:'rgba16-float',color:'linear-srgb',layers:1},
                 {name:'depth',kind:'offscreen',format:'d32-float',color:'device-depth',layers:1})
    bindings.push({pipeline:'tripod',view:'center',output:'hdr',target:'sensor',conversion:'identity'},
                  {pipeline:'tripod',view:'center',output:'z',target:'depth',conversion:'identity'})
}else if(camera&&!cameraOnly){
    const orbit:OutputTarget={name:'orbit',kind:'offscreen',format:'rgba8-unorm',color:'display-srgb',layers:1}
    if(variant==='different'){orbit.width=192;orbit.height=108}
    targets.push(orbit)
    bind('tripod','center','orbit')
}
if(multiLens){
    targets.push({name:'record',kind:'encoder',format:'rgba16-float',color:'linear-srgb',layers:2})
    const lenses=[variant==='camera-strict'?'center':'right','left']
    lenses.forEach((view,targetLayer)=>bindings.push({
        pipeline:'tripod',view,output:'color',target:'record',targetLayer,conversion:'identity'
    }))
}else if(withCamera){
    targets.push({name:'record',kind:'encoder',format:'rgba16-float',color:'linear-srgb',layers:1})
    bindings.push({pipeline:scheduled?'still':'tripod',view:'center',output:'color',target:'record',conversion:'identity'})
}
if(xrRecord){
    targets.push({name:'head-record',kind:'encoder',format:'rgba16-float',color:'linear-srgb',layers:1})
    bindings.push({pipeline:'head',view:'left',output:'color',target:'head-record',conversion:'identity'})
}
if(!offscreen){
    // These two cases must differ only in the desktop binding.
    if(['tripod','xr-tripod','odd','different'].includes(variant))bind('tripod','center','desktop',0,'present')
    else bind('head','left','desktop',0,'present')
}
if(windowOnly){
    targets.push({name:'desktop',kind:'window',format:'negotiated',color:'display-srgb',layers:1})
    if(variant.endsWith('-tripod'))bind('tripod','center','desktop',0,'present')
    else bind('head','left','desktop',0,'present')
    if(variant==='window-pair'){
        targets.push({name:'auxiliary',kind:'window',format:'negotiated',color:'display-srgb',layers:1})
        bind('tripod','center','auxiliary',0,'present')
    }
}
const outputs={version:1,pipelines,targets,bindings} satisfies OutputPlan
export default scene({...studio,outputs})
