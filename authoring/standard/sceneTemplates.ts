import type {RenderAttribute,RenderShader,RenderSampler,RenderSampling,RenderStream} from '../generated/renderer/wire.js'
import type {ShaderEntry} from '../renderer.js'

export type StreamLayout=Omit<RenderStream,'view'>
export interface SceneTemplates {
    version:1
    entries:Record<string,RenderShader>
    streams:Record<string,StreamLayout>
}
export interface Layout {
    stride:number
    attributes:readonly RenderAttribute[]
}
export interface Bindings {
    stream?:(entry:string)=>Layout
    sampler?:(entry:string,name:string)=>RenderSampler|RenderSampling
}

/** Convert the live, reflected interface into public RenderShader data.
 * Leave host slots unbound. Geometry, material and payload sizes are known
 * only when the host installs the compiled scene. */
export function templates(shaders:Readonly<Record<string,ShaderEntry>>,options:Bindings={}):SceneTemplates{
    const entries:SceneTemplates['entries']=Object.create(null)
    const streams:SceneTemplates['streams']=Object.create(null)
    for(const [alias,s] of Object.entries(shaders)){
        const {stage,entry,module,words}=s
        const shader:RenderShader={stage,entry,module,constants:new Array<number>(words).fill(0),args:[]}
        for(const [name,p] of Object.entries(s.ports)){
            if(p.count||p.kind==='acceleration')throw Error('Unsupported scene template port '+alias+'.'+name)
            const sampler=p.kind==='sampler'?options.sampler?.(alias,name):undefined
            shader.args.push({name,binding:p.binding,access:p.access,
                ...(typeof sampler==='object'?{sampling:{...sampler}}:sampler?{sampler}:{})})
        }
        entries[alias]=shader
        if(s.inputs?.length){
            const layout=options.stream?.(alias)
            if(!layout)throw Error('Missing vertex layout for '+alias)
            const attributes=s.inputs.map(location=>{
                const attr=layout.attributes.find(a=>a.location===location)
                if(!attr)throw Error('Missing vertex attribute '+alias+' at '+location)
                return attr
            })
            streams[alias]={stride:layout.stride,attributes}
        }
    }
    return {version:1,entries,streams}
}
