import {Renderer} from '../../../authoring/renderer.js'
import {scene,forward,guides,indices,parameters,texture,rgba8,vertices,edits,
        type Material,type Mesh,type ObjectInstance,type Template} from '../../../authoring/standard/index.js'
import {panorama} from '../../../authoring/standard/environment.js'
import {flat,poster,quad,views,pose,width,height} from './layout.js'

function reject(diagnostic:string,action:()=>unknown){
    try{action()}
    catch(e){
        if(String(e).includes(diagnostic))return
        throw e
    }
    throw Error('Accepted invalid material contract '+diagnostic)
}
export function contracts(){
    const g=new Renderer()
    const mesh=quad(g)
    const m={template:flat}
    const single={mesh,objectId:8}
    function draft(material:Material=m,object:ObjectInstance=single){
        return scene(g,{name:'contract',materials:[material],objects:[object]})
    }
    function change(data:Partial<Mesh>){
        draft(m,{...single,mesh:{...mesh,...data}})
    }
    reject('Unknown material slot',()=>draft(m,{...single,palette:{0:1}}))
    reject('absent material slot',()=>draft(m,{...single,palette:{1:0}}))
    reject('duplicate object id',()=>scene(g,{name:'dupe',materials:[m],objects:[single,single]}))
    reject('Singular instance',()=>draft(m,{...single,current:pose(1,2,0,5)}))
    reject('Missing transparent distance',()=>draft({...m,mode:'alpha'}))
    reject('Cutoff requires',()=>draft({...m,cutoff:.2}))
    reject('Invalid blend mode',()=>parameters({...m,mode:'solid'} as unknown as Material))
    reject('Invalid material factors',()=>parameters({...m,metallic:1.5}))
    // @ts-expect-error A comparison sampler cannot read material maps.
    reject('Invalid material sampler',()=>parameters({...m,sampler:'linear-less-equal'}))
    const distinct=scene(g,{name:'samplers',materials:[m,{...m,sampler:'trilinear-repeat'}],
        objects:[single,{...single,objectId:10,palette:{0:1}}]})
    if(distinct.batches.length!==2)throw Error('Merged incompatible material samplers')
    const sides=scene(g,{name:'sides',materials:[m,{...m,cull:'back'}],
        objects:[single,{...single,objectId:11,palette:{0:1}}]})
    if(sides.batches.length!==2)throw Error('Merged incompatible face culling')
    reject('Invalid float',()=>parameters({...m,custom:[Number.MAX_VALUE,0,0,0]}))
    reject('Geometry stream length',()=>change({previous:g.buffer('previous',64)}))
    reject('Section outside geometry',()=>change({parts:[{count:7,slot:0}]}))
    reject('Section index outside geometry',()=>change({parts:[{count:6,slot:0,offset:1}]}))
    reject('Invalid section vertex offset',()=>change({indices:undefined,parts:[{count:3,slot:0,offset:1}]}))
    reject('Index outside vertex range',()=>indices(g,'bad',[0,1,2],2))
    reject('Degenerate tangent',()=>vertices(g,'bad',[{position:[1,2,3],normal:[0,0,1],tangent:[0,0,1,1],uv:[0,0]}]))
    reject('Unexpected range',()=>scene(g,{name:'wrong',materials:[m],objects:[single],
        supplyMaterials:()=>g.buffer('short',12)}))
    const base=rgba8(g,'base',1,1,[0xffffffff],'srgb')
    const orm=rgba8(g,'orm',1,1,[0xffffffff],'data')
    // @ts-expect-error A normal map can never be a color texture.
    reject('Data texture required',()=>parameters({...m,normalMap:base}))
    // @ts-expect-error A data texture can never be a base color.
    reject('Expected a colour map',()=>parameters({...m,baseMap:orm}))
    reject('Incompatible texture declaration',()=>draft({...m,packedMap:texture(base.view,'data')}))
    reject('Incompatible texture declaration',()=>draft({...m,baseMap:texture(orm.view,'linear')}))
    const options={name:'target',width,height,views,lighting:{sun:[0,0,-1],radiance:[1,1,1]}} as const
    reject('Invalid output selection',()=>forward(g,draft(),{...options,channels:['id','id']}))
    reject('Expected one poster variant',()=>forward(g,draft({template:poster}),{...options,channels:['id']}))
    reject('Missing coverage variant',()=>forward(g,draft({template:{...flat,depth:undefined}}),{...options,prepass:true}))
    const duplicate:Template={...flat,variants:[...flat.variants,...flat.variants]}
    reject('Expected one unlit variant',()=>forward(g,draft({template:duplicate}),options))
    const transparent=draft({...m,mode:'alpha'},{...single,distance:2})
    reject('Auxiliary passes need',()=>forward(g,transparent,{...options,prepass:true}))
    const original={stride:8,words:[0,1,2,3,4,5,6,7,8,9,10,11]}
    const edited={stride:8,words:[0,1,2,0,0,5,6,7,8,9,0,11]}
    const dirty=edits(original,edited)
    if(edits(original,original).length||dirty.length!==2||dirty[0]!.offset!==8||dirty[0]!.words.length!==4||
       dirty[1]!.offset!==40||dirty[1]!.words.length!==2)throw Error('Dirty record coalescing')
    reject('Incompatible update tables',()=>edits(original,{...edited,stride:16}))
}

/** Preflight incompatible targets before allocating the next camera or light tables.
 * Readiness and overlaps are verified by the ordinary graph compiler. */
export function loadContracts(){
    const size={width,height,layers:views.length}
    const linear={...size,format:'rgba16-float',semantic:'linear'} as const
    const options={name:'next',width,height,views,lighting:{sun:[0,0,-1],radiance:[1,1,1]}} as const
    const make=()=>{
        const g=new Renderer()
        const mesh=quad(g)
        const shapes=scene(g,{name:'objects',materials:[{template:flat}],objects:[{objectId:1,mesh}]})
        const first=forward(g,shapes,{...options,name:'first',channels:guides})
        return {g,shapes,first}
    }
    const {g,shapes,first}=make()
    reject('single linear environment',()=>panorama(g,first.color))
    reject('single linear environment',()=>panorama(g,g.slice(first.depth,0,1)))
    reject('single linear environment',()=>panorama(g,g.slice(first.normal!,0,1)))
    reject('single linear environment',()=>panorama(g,g.image('msaa',{...linear,layers:1,samples:4})))
    const load={color:first.color,depth:first.depth}
    reject('Cannot clear and load',()=>forward(g,shapes,{...options,load,clear:[0,0,0,0]}))
    reject('Missing prior attachment id',()=>forward(g,shapes,{...options,load,channels:['id']}))
    // @ts-expect-error Both primary attachments are mandatory for a continuation.
    reject('Missing prior attachment depth',()=>forward(g,shapes,{...options,load:{color:first.color}}))
    const color=(c:typeof load.color)=>forward(g,shapes,{...options,load:{...load,color:c}})
    for(const incompatible of [
        g.image('format',{...linear,format:'rgba8-unorm'}),
        g.image('semantic',{...linear,semantic:'data'}),
        g.image('sampleCount',{...linear,samples:4}),
        g.image('dimensions',{...linear,height:height+1}),
        g.slice(first.color,0,1),
        g.externalImage('borrowed',linear)
    ])reject('Incompatible prior attachment color',()=>color(incompatible))
    reject('Incompatible prior attachment depth',()=>forward(g,shapes,{...options,load:{...load,depth:first.color}}))
    reject('Incompatible prior attachment id',()=>forward(g,shapes,{...options,channels:['id'],
        load:{...load,id:first.normal}}))
    reject('Foreign renderer view',()=>color(new Renderer().image('foreign',linear)))

    for(const fault of ['missing','alias','partial','unstored','valid'] as const){
        const {g,shapes,first}=make()
        const target=g.image('sliced',{...linear,width:2*width,height:2*height,mips:2,layers:4})
        const selected=g.slice(target,1,2,1)
        if(fault!=='missing')g.copy('copy',first.color,selected)
        const color=fault==='partial'?g.slice(target,2,2,1):selected
        const depth=fault==='unstored'?g.image('fresh',{...size,format:'depth32-float',semantic:'depth'}):first.depth
        const result=forward(g,shapes,{...options,channels:guides,prepass:true,load:{
            color,depth,id:first.id,material:first.material,normal:first.normal,
            motion:fault==='alias'?first.normal:first.motion
        }})
        const compile=()=>g.plan({output:{view:result.color}})
        if(fault==='valid')compile()
        else reject(fault==='alias'?'conflicting write':'uninitialized read',compile)
    }
}
