// The same studio stage and shader run three times. Only the selected
// material changes. No new meshes, images, target adapters or actor poses.
import {studio} from '../../authoring/studio.js'
import {asset,emissionFrom,scene,type OutputPlan,type RenderPipeline} from '../../authoring/sdk.js'

const mode=asset('case',s=>s.trim().replace(/^material-/, ''))
if(!['base','live','reverse','mono'].includes(mode))throw Error('Unknown material test')
const named=studio.world!.instances[1]!
const rig={
    name:'booth',views:[{name:'near',source:'camera',camera:{yaw:-.45}},
                        {name:'across',source:'camera',camera:{yaw:.51}}],
    outputs:[{name:'light',stage:'linear'},{name:'distance',stage:'depth'}]
} as const
const camera:RenderPipeline={
    ...rig,views:[...rig.views],outputs:[...rig.outputs],grouping:'auto',width:192,height:108,samples:4
}
if(mode==='reverse'){
    camera.grouping='strict'
    camera.groups=[{views:['across','near']}]
}
if(mode==='mono')camera.grouping='disabled'
const screen=(name:string,view:'near'|'across'):RenderPipeline=>({
    name,views:[{name:'left',source:'scene',sourceIndex:0},{name:'right',source:'scene',sourceIndex:1}],
    grouping:'auto',samples:1,outputs:[{name:'color',stage:'linear'},{name:'z',stage:'depth'}],
    ...(mode==='base'?{after:[rig.name]}:{materials:[emissionFrom(named.name,rig,{output:'light',view})]})
})
const main=screen('main','near'),other=screen('second','across')
main.outputs.push({name:'monitor',stage:'display'})
const outputs:OutputPlan={version:1,pipelines:[main,other,camera],targets:[],bindings:[]}
function publish(p:RenderPipeline,output:string,target:string,depth=false){
    outputs.targets.push({name:target,kind:'offscreen',layers:2,format:depth?'d32-float':'rgba16-float',
        color:depth?'device-depth':'linear-srgb',...(p.width?{width:p.width,height:p.height!}:{})})
    for(const [targetLayer,view] of p.views.entries())
        outputs.bindings.push({pipeline:p.name,view:view.name,output,target,targetLayer,conversion:'identity'})
}
publish(main,'color','primary')
publish(main,'z','visibility',true)
publish(camera,'light','source')
publish(other,'color','alternate')
if(mode==='live'){
    const original=main.materials![0]!
    function reject(patch:Record<string,unknown>,message:string){
        main.materials=[{...original,...patch}]
        try{scene({...studio,outputs})}
        catch(e){if(String(e).includes(message))return;throw e}
        finally{main.materials=[original]}
        throw Error('Missing rejection for '+message)
    }
    reject({slot:'unlisted'},'outputs')
    reject({plane:'yx'},'outputs')
    reject({object:'missing'},'visible stage object')
    reject({source:{...original.source,pipeline:'main'}},'another pipeline')
    reject({source:{...original.source,output:'distance'}},'linear image')
    reject({source:{...original.source,view:'far'}},'unknown view')
    if(false){
        // @ts-expect-error Only a declared view can supply a layer.
        emissionFrom(named.name,rig,{output:'light',view:'far'})
        // @ts-expect-error A depth image cannot supply linear emission.
        emissionFrom(named.name,rig,{output:'distance',view:'near'})
        // @ts-expect-error A missing image is not a linear output.
        emissionFrom(named.name,rig,{output:'unknown',view:'near'})
    }
}
export default scene({...studio,outputs})
