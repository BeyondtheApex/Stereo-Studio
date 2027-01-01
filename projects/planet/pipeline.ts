import {Renderer,type View} from 'studio/renderer'
import {illuminate,energize,scatterLight,integrate,visibility,project,surface,droplet,precipitate,projectBead,depositWater,binLights,compose,accumulate,bloom,finish} from 'studio/shaders'
import {settings} from './settings.js'

const {width,height,views,steps,fields,count,debug,cloudWidth,cloudHeight}=settings
const g=new Renderer()
const groups=(w:number,h:number)=>[Math.ceil(w/8),Math.ceil(h/8),1] as const
const linear='linear-clamp' as const
const tiled={min:'linear',mag:'linear',mip:'linear',u:'repeat',v:'repeat',w:'repeat'} as const
const grid=groups(width,height)
const frame=g.externalBuffer('frame',32*16)
const maxBeads=2048
const film=g.externalBuffer('film',maxBeads*32)
const parts=g.externalBuffer('parts',count*80)
const vertices=g.externalBuffer('vertices',settings.vertices*32)
const indices=g.externalBuffer('indices',settings.indices*4)
const channel=g.externalBuffer('channel',settings.segments*32)
const lights=settings.lights
if(lights<1||lights>1024)throw Error("Lamp mask capacity")
const lamps=g.externalBuffer('lamps',lights*48)
const station=g.externalAcceleration('station')
const shape=g.externalImage('shape',{...fields.shape,streamMips:true,format:'rgba8-unorm',semantic:'data'})
const weather=g.externalImage('weather',{...fields.weather,format:'rgba8-unorm',semantic:'data'})
const paint=g.externalImage('paint',{...fields.paint,streamMips:true,format:'rgba8-unorm',semantic:'data'})
const opticalDepth=g.image('opticalDepth',{width:224,height:224,depth:96,format:'r16-float',semantic:'data'})
const medium={frame,shape,weather,repeatMap:tiled}
g.dispatch('sunColumns',g.bind(illuminate,{...medium,opticalDepth},{}),groups(224,224))
// One transient burst-centred grid per order. Both eyes see the same
// in-cloud source distribution. Inactive flashes never read the grid.
const burstGrid={width:96,height:80,depth:48,format:'rg16-float',semantic:'data'} as const
const burstGroups=[burstGrid.width/4,burstGrid.height/4,burstGrid.depth/4] as const
let stormLight=g.image('leader',burstGrid)
g.dispatch('energize',g.bind(energize,{...medium,radiance:stormLight},{}),burstGroups)
for(const [i,stride] of [1.4,2.25,3.7,5.8,8.4].entries()){
    const radiance=g.image('scatter'+i,burstGrid)
    g.dispatch('scatter'+i,g.bind(scatterLight,{frame,radiance,previousLight:stormLight,linearClamp:linear},{stride}),burstGroups)
    stormLight=radiance
}
const commands=g.buffer('commands',count*20)
g.elements('visibility',g.bind(visibility,{frame,parts,commands},{limit:count}),count)
const layered={width,height,layers:views}
const base=g.image('base',{...layered,format:'rgba8-srgb',semantic:'linear'})
const normal=g.image('normal',{...layered,format:'rgba16-float',semantic:'data'})
const depth=g.image('depth',{...layered,format:'depth32-float',semantic:'depth'})
g.draw({name:'platform',vertex:g.bind(project,{frame,parts,vertices},{}),
    fragment:g.bind(surface,{frame,paint,wrapPaint:tiled},{}),
    vertices:settings.vertices,indices,instances:count,indirect:commands,drawCount:count,
    colors:[{view:base},{view:normal}],depth:{view:depth,clear:0,compare:'greater'},
    mask:views>1?(1<<views)-1:0})
const drops=g.image('drops',{...layered,format:'r11g11b10-float',semantic:'linear'})
g.draw({name:'precipitation',vertex:g.bind(droplet,{frame},{}),fragment:g.bind(precipitate,{},{}),
    vertices:6,instances:24576,colors:[{view:drops,blend:'add'}],
    depth:{view:depth,load:'load',write:false,compare:'greater'},mask:views>1?(1<<views)-1:0})
// Deposit a continuous thickness field before refraction. Overlapping caps
// and the wet track behind a moving head share a single surface normal.
const glass=g.image('glass',{...layered,format:'rgba16-float',semantic:'data'})
g.draw({name:'lensFilm',vertex:g.bind(projectBead,{frame,film},{}),fragment:g.bind(depositWater,{},{}),
    vertices:6,instances:maxBeads,colors:[{view:glass,blend:'add',clear:[0,0,0,0]}],mask:views>1?(1<<views)-1:0})
const image=g.image('image',{...layered,format:'rgba8-unorm',semantic:'display'})
const outputs:Record<string,{view:View,readback?:boolean}>={image:{view:image,readback:true}}
const rgba={width,height,format:'rgba16-float',semantic:'linear'} as const
if(debug)for(const [name,view] of Object.entries({depth,base,normal,commands,drops,glass}))outputs[name]={view,readback:true}
for(let eye=0;eye<views;eye++){
    const key=(name:string)=>name+'_'+eye
    const layer=(v:View<'image'>)=>g.slice(v,eye,1)
    const sky=g.image(key('sky'),{...rgba,width:cloudWidth,height:cloudHeight})
    g.dispatch(key('atmosphere'),g.bind(integrate,{...medium,lightField:opticalDepth,linearClamp:linear,sky,channel,stormLight},
        {eye,steps,segments:settings.segments}),groups(cloudWidth,cloudHeight))
    const current=g.image(key('current'),rgba)
    const motion=g.image(key('motion'),{width,height,format:'rg16-float',semantic:'data'})
    const tileX=Math.ceil(width/16),tileY=Math.ceil(height/16)
    const lightLists=g.buffer(key('lightLists'),tileX*tileY*4*(1+Math.ceil(lights/32)))
    g.dispatch(key('binLights'),g.bind(binLights,{frame,lamps,lightLists},{eye,lights}),[tileX,tileY,1])
    g.dispatch(key('lighting'),g.bind(compose,{frame,parts,vertices,indices,albedo:layer(base),surfaceData:layer(normal),
        depth:layer(depth),atmosphere:sky,bilinear:linear,station,current,motion,lamps,lightLists},{eye,lights}),grid)
    const history=g.externalImage(key('prev_resolved'),rgba),resolved=g.image(key('resolved'),rgba)
    g.dispatch(key('temporal'),g.bind(accumulate,{frame,current,motion,history,bilinear:linear,resolved},{}),grid)
    outputs[key('resolved')]={view:resolved}
    const w=Math.ceil(width/4),h=Math.ceil(height/4)
    const glow=g.image(key('glow'),{...rgba,width:w,height:h})
    g.dispatch(key('bloom'),g.bind(bloom,{color:resolved,bilinear:linear,small:glow},{}),groups(w,h))
    g.dispatch(key('display'),g.bind(finish,{frame,color:resolved,bilinear:linear,glow,drops:layer(drops),glass:layer(glass),display:layer(image)},{eye}),grid)
    if(debug)for(const [name,view] of Object.entries({sky,current,motion,hdr:resolved}))outputs[key(name)]={view,readback:true}
}
export default g.plan(outputs,settings.diagnostics)
