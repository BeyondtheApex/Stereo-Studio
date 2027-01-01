// One physical camera pair feeds arbitrary file layouts. The single-camera
// branch deliberately mixes Z consumers and color-only consumers in a group.
import {scene,type OutputPlan,type RenderPipeline,asset,schedule,rotary} from '../../authoring/sdk.js'
import {studio} from '../../authoring/studio.js'

const variant=asset('case',text=>text.trim())
const group=variant.split('-')[0]??''
const routed=['array','split','strict'].includes(group)
if(!['instant','integrate','reference','frozen','all','no-exr'].includes(variant)&&
   !(routed&&[group+'-reference',group+'-frozen'].includes(variant)))throw new Error('Unknown paired camera case')
const stereo:RenderPipeline={
    name:'stereo',grouping:'auto',samples:1,
    views:[{name:'left',source:'scene',sourceIndex:0},{name:'right',source:'scene',sourceIndex:1}],
    outputs:[{name:'display',stage:'display'},{name:'radiance',stage:'linear'},{name:'geometry',stage:'depth'}]
}
const outputs:OutputPlan={
    version:1,pipelines:[stereo],
    targets:[{name:'eyes',kind:'offscreen',format:'rgba8-unorm',color:'display-srgb',layers:2}],
    bindings:stereo.views.map(({name},targetLayer)=>({
        pipeline:'stereo',view:name,output:'display',target:'eyes',targetLayer,conversion:'identity'
    }))
}
const file=(name:string,layers:number,size?:{width:number,height:number})=>
    outputs.targets.push({name,kind:'encoder',format:'rgba16-float',color:'linear-srgb',layers,...size})

if(variant==='frozen'||variant==='reference'){
    const delayed=variant==='frozen'
    for(const [pipeline,yaw] of [['slow',.47],['fast',-.31]] as const){
        const branch:RenderPipeline={name:pipeline,grouping:'auto',samples:1,
            views:[{name:'lens',source:'camera',camera:{yaw}}],
            outputs:[{name:'radiance',stage:'linear'},{name:'geometry',stage:'depth'}]}
        if(delayed)branch.schedule={clock:'progressive',snapshot:'frozen',event:'capture',budgetUs:50}
        outputs.pipelines.push(branch)
        // Exercise both selection orders, including a Z reader waiting after
        // initial color-only retirement, when the world no longer exists.
        for(const [index,paired] of (pipeline==='slow'?[false,true,true]:[true,false]).entries()){
            const target=pipeline+index
            file(target,1)
            outputs.bindings.push({pipeline,view:'lens',output:'radiance',target,conversion:'identity',
                ...(paired?{depth:'geometry'}:{})})
        }
    }
}else{
    const pipeline=routed?'camera':'stereo'
    if(routed){
        const branch:RenderPipeline={
            name:pipeline,grouping:group==='split'?'disabled':group==='strict'?'strict':'auto',samples:4,
            views:[...stereo.views],
            outputs:[{name:'radiance',stage:'linear'},{name:'geometry',stage:'depth'}]
        }
        if(group==='strict'){
            branch.views.push({name:'tripod',source:'camera',camera:{yaw:.48}})
            branch.groups=[{views:['right','left']},{views:['tripod']}]
        }
        if(variant.endsWith('-frozen'))branch.schedule=group==='split'?
            {clock:'event',snapshot:'frozen',event:'capture'}:
            {clock:'progressive',snapshot:'frozen',event:'capture',budgetUs:50}
        outputs.pipelines.push(branch)
    }
    const binding={pipeline,output:'radiance',depth:'geometry'} as const
    for(const target of ['straight','reverse','plain']){
        file(target,2)
        stereo.views.forEach(({name},lane)=>outputs.bindings.push({
            pipeline,view:name,output:'radiance',target,targetLayer:target==='reverse'?1-lane:lane,
            conversion:'identity',...(target==='plain'&&variant!=='all'?{}:{depth:'geometry'})
        }))
    }
    file('crop',1)
    outputs.bindings.push({...binding,view:'left',target:'crop',conversion:'identity',
        sourceRegion:{x:7,y:5,width:303,height:167},targetRegion:{x:3,y:2,width:303,height:167}})
    file('scale',1,{width:104,height:58})
    outputs.bindings.push({...binding,view:'right',target:'scale',conversion:'scale',
        sourceRegion:{x:4,y:3,width:312,height:174}})
    if(group==='strict'){
        file('tripod',1)
        outputs.bindings.push({...binding,view:'tripod',target:'tripod',conversion:'identity'})
    }
}

export default scene({...studio,outputs,
    output:{...studio.output,dng:false,preview:variant==='no-exr',exr:variant!=='no-exr'},
    ...(variant==='integrate'?{sequence:schedule({shutter:rotary(90,180,3,'triangle')})}:{})})
