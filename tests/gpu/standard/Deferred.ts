import {Renderer} from '../../../authoring/renderer.js'
import {scene,forward,filter,rgba8,lightBuffers,float,type Buffer,type Lighting,type Material,
        type ObjectInstance,type Supply,type Template} from '../../../authoring/standard/index.js'
import {panorama} from '../../../authoring/standard/environment.js'
import {attributes,directShade,emissiveShade,fullscreen,probePanorama,resolveLighting} from 'studio/shaders'
import {flat,shifted,width,height,views,pose,quad} from './layout.js'
import {loadContracts} from './contracts.js'

loadContracts()
const g=new Renderer()
// Three directional colors and a seam between red and blue. Both poles
// are uniform so filtering over the pole would change the expected colors.
const sky=panorama(g,g.image('sky',{width:8,height:4,format:'rgba32-float',semantic:'linear',
    initial:Array.from({length:32},(_,i)=>{
        const x=i%8
        const rgb=i<8?[1,1,1]:i>=24?[1,1,0]:x<3?[1,0,0]:x<5?[.5,1,.25]:x<7?[0,1,0]:[0,0,1]
        return [...rgb,1].map(float)
    }).flat()}))
const channels=['normal','motion'] as const
const geometry:Template={...flat,name:'geometry',variants:[
    {channels,shade:(g,{materials,baseMap,normalMap,packedMap,materialSampler})=>
        g.bind(attributes,{materials,baseMap,normalMap,packedMap,materialSampler},{})}
]}
const direct:Template={...flat,name:'direct',variants:[
    {channels,shade:(g,{materials,baseMap,normalMap,packedMap,materialSampler,lighting})=>
        g.bind(directShade,{materials,baseMap,normalMap,packedMap,materialSampler,lighting,...sky},{})}
]}
const emission:Template={...flat,name:'emissive',variants:[
    {channels,shade:(g,{materials,baseMap,normalMap,materialSampler})=>
        g.bind(emissiveShade,{materials,baseMap,normalMap,materialSampler},{})}
]}

const mesh=quad(g)
const mask=rgba8(g,'half',2,1,[0x00ffffff,0xffffffff],'linear')
const materials:Material[]=[
    {template:geometry,base:[.5,.25,.125,1]},
    {template:emission,base:[1,0,0,1]},
    {template:{...emission,vertex:shifted.vertex},mode:'clip',base:[0,0,1,1],baseMap:mask,emission:[0,.125,0]},
    {template:flat,mode:'alpha',base:[0,1,0,.5]},
    {template:flat,mode:'alpha',base:[0,0,1,.5]}
]
function object(i:number,x:number,y:number,w:number,h:number,z:number):ObjectInstance{
    return {mesh,objectId:i+1,current:pose(x,y,w,h,z),palette:{0:i}}
}
const display=scene(g,{name:'display',materials,objects:[
    {...object(0,4,4,36,20,.5),previous:pose(2,4,36,20,.5)},
    object(1,24,4,36,16,.75),object(2,8,6,16,10,.25),
    {...object(3,26,8,28,10,.125),distance:1},
    {...object(4,0,8,12,8,.875),distance:2}
]})

// Both implementations share one set of records and camera values.
const constants=new Map<string,Buffer>()
const supply:Supply=(name,table)=>{
    const key=JSON.stringify(table)
    let value=constants.get(key)
    if(!value){
        value=g.buffer(name,table.words.length*4,table.words)
        constants.set(key,value)
    }
    return value
}
const lighting:Lighting={sun:[0,0,-1],radiance:[1.25,.75,1.75],ambient:[.5,.25,1]}
const rig=lightBuffers(g,'shared',lighting,supply)
const options={width,height,views,lighting,supplyViews:supply,supplyLights:supply}
const batches=display.batches
const reference=forward(g,{...display,batches:batches.map(b=>b.material.template===geometry?
    {...b,material:{...b.material,template:direct}}:b)},{...options,name:'reference',channels})

const early=batches.filter(b=>b.material.template===geometry)
const late=batches.filter(b=>b.material.template!==geometry&&b.material.mode!=='alpha')
const transparent=batches.filter(b=>b.material.mode==='alpha')
const first=forward(g,{...display,batches:early},{...options,name:'attributes',channels})
const shaded=filter(g,'lighting',first,{
    vertex:g.bind(fullscreen,{},{}),
    fragment:g.bind(resolveLighting,{albedo:first.color,worldNormal:first.normal!,lighting:rig.lighting,...sky},{})
})
const after=forward(g,{...display,batches:late},{...options,name:'opaque',channels,prepass:true,
    load:{color:shaded,depth:first.depth,normal:first.normal,motion:first.motion}})
const final=forward(g,{...display,batches:transparent},{...options,name:'transparent',
    load:{color:after.color,depth:after.depth}})
if(final.color!==shaded||final.depth!==first.depth||after.motion!==first.motion||
    after.normal!==first.normal||after.id||after.material)throw Error('Unexpected attachment allocation')
const probe=g.image('directions',{width:6,height:1,layers:views.length,format:'rgba16-float',semantic:'linear'})
g.draw({name:'directions',vertex:g.bind(fullscreen,{},{}),fragment:g.bind(probePanorama,sky,{}),
    mask:first.mask,vertices:3,colors:[{view:probe}]})
export default g.plan({
    directions:{view:probe,readback:true},
    directColor:{view:reference.color,readback:true},directDepth:{view:reference.depth,readback:true},
    directNormal:{view:reference.normal!,readback:true},directMotion:{view:reference.motion!,readback:true},
    color:{view:final.color,readback:true},depth:{view:final.depth,readback:true},
    normal:{view:after.normal!,readback:true},motion:{view:after.motion!,readback:true}
})
