import {Renderer} from 'studio/renderer'
import {classify,project,geometry,detailed,decal,glass} from 'studio/shaders'
import {settings} from './settings.js'

export function sceneInputs(g:Renderer){
    const {files,textures:desc}=settings
    const inputs=Object.fromEntries(files.map(f=>[f.name,g.externalBuffer(f.name,f.bytes)]))
    const textures=g.table(desc.map(({width,height,mips,format},i)=>g.externalImage('tex_'+i,{
        width,height,mips,format,semantic:format==='bc7-srgb'?'linear':'data'})),{capacity:desc.length})
    const maps='trilinear-repeat' as const
    return {inputs,maps,textures}
}

export function geometryPasses(g:Renderer){
    const {stats,width,height,views:list}=settings
    if(stats.materials>65536||stats.instances>30720)throw Error('Surface identifier exceeds varying or half-float token range')
    const {inputs,maps,textures}=sceneInputs(g)
    const layers=list.length,mask=layers>1?(1<<layers)-1:0
    const lights=inputs.lights!
    const frame=g.externalBuffer('frame',(6+layers*8)*16)
    const objects=inputs.objects!,vertices=inputs.vertices!,materials=inputs.materials!,indices=inputs.indices!
    const commands=g.buffer('commands',stats.instances*20)
    g.elements('frustum',g.bind(classify,{objects,frame,commands},{count:stats.instances}),stats.instances)
    const vertex=g.bind(project,{objects,vertices,frame},{})
    const size={width,height,layers}
    const base=g.image('base',{...size,format:'rgba8-srgb',semantic:'linear'})
    const normal=g.image('normal',{...size,format:'rgba16-float',semantic:'data'})
    const f0=g.image('f0',{...size,format:'rgba8-unorm',semantic:'data'})
    const emission=g.image('emission',{...size,format:'r11g11b10-float',semantic:'linear'})
    const z=g.image('depth',{...size,format:'depth32-float',semantic:'depth'})
    const common={vertex,indices,vertices:stats.vertices,instances:stats.instances,mask}
    const n=stats.groups[0]+stats.groups[1],d=stats.groups[2],b=stats.groups[3]
    const batch=(first:number,drawCount:number)=>({...common,drawCount,indirect:g.slice(commands,20*first,20*drawCount)})
    const surface={materials,textures,maps}
    const original=settings.debug?g.image('unlit',{...size,format:'rgba8-srgb',semantic:'linear'}):undefined
    const fragment=original?g.bind(detailed,{...surface,frame},{}):g.bind(geometry,{...surface,frame},{})
    g.draw({...batch(0,n),name:'gbuffer',fragment,
        colors:[{view:base},{view:normal},{view:f0},{view:emission},...(original?[{view:original}]:[])],
        depth:{view:z}})
    g.draw({...batch(n,d),name:'decals',fragment:g.bind(decal,surface,{}),
        colors:[{view:base,load:'load',blend:'alpha'}],depth:{view:z,load:'load',write:false,compare:'less-equal'}})
    const pane=g.image('pane',{...size,format:'rgba16-float',semantic:'data'})
    const tint=g.image('tint',{...size,format:'rgba8-unorm',semantic:'linear'})
    const paneZ=g.image('paneZ',{...size,format:'depth32-float',semantic:'depth'})
    g.draw({...batch(n+d,b),name:'glass',fragment:g.bind(glass,{...surface,frame},{}),
        colors:[{view:pane},{view:tint,clear:[0,0,0,0]}],depth:{view:paneZ}})
    return {frame,objects,vertices,materials,indices,lights,volumes:inputs.volumes!,field:inputs.field!,lightGrid:inputs.lightGrid!,noise:inputs.noise!,maps,textures,base,normal,
        original,f0,emission,z,pane,tint,paneZ,list,commands}
}
