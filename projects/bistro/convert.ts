// Offline static glTF 2.0 subset. Run with Node 24+ (native type stripping).
import {closeSync, openSync, readFileSync, readSync, writeFileSync, mkdirSync, statSync} from 'node:fs'
import {join, resolve, relative, dirname, isAbsolute} from 'node:path'
import {pathToFileURL} from 'node:url'
import {createHash} from 'node:crypto'
import {blueNoise} from './noise.ts'
import {practicals} from './views.ts'
import {lightGrid} from './grid.ts'
import {volumeLayout} from './field-layout.ts'

type Vec = number[]
type Ref = {index:number,texCoord?:number,scale?:number}
type Node = {name:string,children?:number[],mesh?:number,camera?:number,translation?:Vec,rotation?:Vec,
    scale?:Vec,matrix?:Vec,extensions?:{KHR_lights_punctual?:{light:number}}}
type Primitive = {mode?:number,material:number,attributes:Record<string,number>,indices?:number}
type Material = {name:string,doubleSided?:boolean,alphaMode?:string,alphaCutoff?:number,
    emissiveTexture?:Ref,normalTexture?:Ref,emissiveFactor?:Vec,
    pbrMetallicRoughness?:{baseColorTexture?:Ref,baseColorFactor?:Vec,metallicRoughnessTexture?:Ref,
        metallicFactor?:number,roughnessFactor?:number},
    extensions?:{KHR_materials_transmission?:{transmissionFactor?:number,transmissionTexture?:Ref},
        KHR_materials_pbrSpecularGlossiness?:{diffuseFactor?:Vec,diffuseTexture?:Ref,specularFactor?:Vec,
            glossinessFactor?:number,specularGlossinessTexture?:Ref}}}
type Sparse = {count:number,indices:{bufferView:number,componentType:number,byteOffset?:number},
    values:{bufferView:number,byteOffset?:number}}
type Accessor = {bufferView?:number,componentType:number,byteOffset?:number,type:string,count:number,
    normalized?:boolean,sparse?:Sparse}
type Scene = {asset:{version:string},extensionsRequired?:string[],scene?:number,scenes:{nodes:number[]}[],
    buffers:{uri:string,byteLength:number}[],bufferViews:{buffer:number,byteLength:number,byteOffset?:number,byteStride?:number}[],
    accessors:Accessor[],nodes:Node[],meshes:{primitives:Primitive[]}[],materials:Material[],
    textures:{extensions?:{MSFT_texture_dds?:{source:number}}}[],images:{uri:string}[],
    extensions?:{KHR_lights_punctual?:{lights:{name:string,intensity:number,color?:Vec,range?:number,type:string}[]}}}
function check(ok:unknown,why:string):asserts ok { if(!ok)throw Error(why) }
const unit=[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]
const seq=(n:number)=>Array.from({length:n},(_,i)=>i)
const sum=(v:Vec)=>v.reduce((a,b)=>a+b,0)
const dot=(a:Vec,b:Vec)=>sum(a.map((x,i)=>x*b[i]))
const cross=(a:Vec,b:Vec)=>[a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]]
const norm=(a:Vec)=>a.map(x=>x/Math.hypot(...a))
const rows=(m:Vec)=>seq(3).map(i=>m.slice(4*i,4*i+3))
export function local(node:Node){
    if(node.matrix)return unit.map((_,i)=>node.matrix![i%4*4+(i>>2)])
    const [x,y,z,w]=node.rotation??[0,0,0,1],s=node.scale??[1,1,1],t=node.translation??[0,0,0]
    return [1-2*(y*y+z*z),2*(x*y-w*z),2*(x*z+w*y),t[0],
        2*(x*y+w*z),1-2*(x*x+z*z),2*(y*z-w*x),t[1],
        2*(x*z-w*y),2*(y*z+w*x),1-2*(x*x+y*y),t[2],0,0,0,1].map((v,i)=>v*(s[i%4]??1))
}
export const product=(a:Vec,b:Vec)=>unit.map((_,i)=>sum(seq(4).map(k=>a[(i&12)+k]*b[4*k+i%4])))
const pos=(m:Vec)=>[m[3],m[7],m[11]]
function fileAt(root:string,name:string){
    const result=resolve(root,decodeURIComponent(name)),r=relative(root,result)
    check(!r.startsWith('..')&&!isAbsolute(r),'External URI '+name)
    return result
}
export function reader(g:Scene,buffers:Buffer[]){
    function view(id:number,off:number,n:number,size:number){
        const s=g.bufferViews[id],stride=s.byteStride??size
        const at=(s.byteOffset??0)+off
        check(Number.isSafeInteger(n)&&n>0&&stride>=size&&off>=0&&at>=0&&off+(n-1)*stride+size<=s.byteLength&&
            (s.byteOffset??0)+s.byteLength<=buffers[s.buffer].byteLength,'Invalid bufferView '+id)
        return {src:buffers[s.buffer],stride,at}
    }
    return (a:number,type:string,repair=false)=>{
        const x=g.accessors[a],lanes=['','SCALAR','VEC2','VEC3','VEC4'].indexOf(type)
        check(x&&lanes>0&&x.type===type&&!x.normalized&&
            (lanes===1?[5121,5123,5125].includes(x.componentType):x.componentType===5126),'Unsupported accessor '+a)
        const byte=(k:number)=>k===5121?1:k===5123?2:4,size=byte(x.componentType)*lanes
        const array=lanes===1?new Uint32Array(x.count):new Float32Array(x.count*lanes)
        const copy=(id:number,off:number,n:number,indices?:Uint32Array)=>{
            const {src,at,stride}=view(id,off,n,size)
            if(!indices&&stride===size&&size%4===0){
                new Uint8Array(array.buffer).set(src.subarray(at,at+n*size))
                return
            }
            for(let i=0;i<n;i++){
                const j=indices?indices[i]:i,u=at+i*stride
                if(lanes===1)array[j]=src.readUIntLE(u,size)
                else for(let k=0;k<lanes;k++)array[j*lanes+k]=src.readFloatLE(u+4*k)
            }
        }
        if(x.bufferView!==undefined)copy(x.bufferView,x.byteOffset??0,x.count)
        if(x.sparse){
            const {indices:h,values,count}=x.sparse
            check([5121,5123,5125].includes(h.componentType)&&count<=x.count,'Invalid sparse accessor '+a)
            const bytes=byte(h.componentType),{src,at,stride}=view(h.bufferView,h.byteOffset??0,count,bytes)
            const indices=new Uint32Array(count)
            for(let i=0;i<count;i++){
                indices[i]=src.readUIntLE(at+i*stride,bytes)
                check(indices[i]<x.count&&(!i||indices[i]>indices[i-1]),'Sparse index outside accessor '+a)
            }
            copy(values.bufferView,values.byteOffset??0,count,indices)
        }
        check(repair||array.every(Number.isFinite),'Non-finite accessor '+a)
        return array
    }
}

function dds(root:string,uri:string){
    const file=fileAt(root,uri),h=Buffer.alloc(148),fd=openSync(file,'r')
    try{check(readSync(fd,h)===148,'Short DDS '+uri)}finally{closeSync(fd)}
    const u=(i:number)=>h.readUInt32LE(i)
    check(h.toString('ascii',0,4)==='DDS '&&u(4)===124&&h.toString('ascii',84,88)==='DX10'&&
        [98,99].includes(u(128))&&u(132)===3&&u(140)===1,'Expected BC7 Texture2D '+uri)
    const width=u(16),height=u(12),mips=u(28)
    check(width&&height&&mips>0&&mips<=1+Math.floor(Math.log2(Math.max(width,height))),'Bad DDS dimensions '+uri)
    const bytes=sum(seq(mips).map(i=>Math.ceil(Math.max(1,width>>i)/4)*Math.ceil(Math.max(1,height>>i)/4)*16))
    check(statSync(file).size===148+bytes,'Invalid DDS mip chain '+uri)
    return {uri,width,height,mips,bytes,format:u(128)===99?'bc7-srgb':'bc7-unorm'}
}

// FBX2glTF sometimes emits NaNs or zero-length tangents. Derive a UV frame
// from the adjacent faces only for the damaged vertices. Use a stable
// orthogonal direction when no face has a non-degenerate UV chart.
export function repairTangents(P:ArrayLike<number>,N:ArrayLike<number>,UV:ArrayLike<number>,
    I:ArrayLike<number>,T:Float32Array){
    const bad=new Map<number,Vec>()
    for(let i=0;i<T.length;i+=4){
        const length=Math.hypot(T[i],T[i+1],T[i+2])
        if(!(length>.2&&length<5)||Math.abs(T[i+3])!==1)bad.set(i/4,[0,0,0,0,0,0])
    }
    if(!bad.size)return 0
    for(let i=0;i<I.length;i+=3){
        const a=I[i],b=I[i+1],c=I[i+2]
        if(!(bad.has(a)||bad.has(b)||bad.has(c)))continue
        const u=UV[b*2]-UV[a*2],v=UV[b*2+1]-UV[a*2+1],s=UV[c*2]-UV[a*2],t=UV[c*2+1]-UV[a*2+1]
        const det=u*t-v*s
        if(Math.abs(det)<1e-12)continue
        for(const j of [a,b,c]){
            const f=bad.get(j)
            if(f)for(let k=0;k<3;k++){
                const p=P[b*3+k]-P[a*3+k],q=P[c*3+k]-P[a*3+k]
                f[k]+=(p*t-q*v)/det
                f[k+3]+=(q*u-p*s)/det
            }
        }
    }
    for(const [i,f] of bad){
        const n=norm(seq(3).map(k=>N[i*3+k]))
        let t=cross(cross(f,n),n).map(v=>-v)
        if(Math.hypot(...t)<1e-8)t=cross(n,Math.abs(n[1])<.9?[0,1,0]:[1,0,0])
        T.set([...norm(t),dot(cross(n,t),f.slice(3))<0?-1:1],4*i)
    }
    check(T.every(Number.isFinite),'Invalid tangent after repair')
    return bad.size
}
export function convert(source:string,out:string){
    const root=dirname(resolve(source)),g:Scene=JSON.parse(readFileSync(source,'utf8'))
    check(g.asset.version==='2.0'&&(g.extensionsRequired??[]).every(e=>['KHR_materials_pbrSpecularGlossiness',
        'KHR_materials_transmission','MSFT_texture_dds','KHR_lights_punctual'].includes(e)),'Unsupported required extensions')
    const get=reader(g,g.buffers.map(({uri,byteLength})=>{
        const data=readFileSync(fileAt(root,uri))
        check(data.byteLength===byteLength,'Truncated '+uri)
        return data
    }))
    const textures=g.textures.map((t,i)=>{
        const src=t.extensions?.MSFT_texture_dds?.source
        check(src!==undefined&&g.images[src],'Missing DDS source '+i)
        return dds(root,g.images[src].uri)
    })
    const factors:number[]=[],materials=g.materials.map((m,i)=>{
        const sg=m.extensions?.KHR_materials_pbrSpecularGlossiness,mr=m.pbrMetallicRoughness
        const trans=m.extensions?.KHR_materials_transmission
        check(!trans?.transmissionTexture,'Unsupported textured transmission '+m.name)
        const tex=(r?:Ref,linear=false)=>{
            if(!r)return -1
            check(!r.texCoord&&textures[r.index]?.format===(linear?'bc7-unorm':'bc7-srgb'),
                'Invalid texture '+r.index+' at '+m.name)
            return r.index
        }
        const transmission=trans?.transmissionFactor??0
        const mode=transmission>0?3:m.alphaMode==='BLEND'?2:m.alphaMode==='MASK'?1:0
        const map=sg?.diffuseTexture??mr?.baseColorTexture??m.normalTexture
        const texSize=map?Math.max(textures[map.index].width,textures[map.index].height):1
        // Six float4 rows. Keep F0 in RGB, not a metallic approximation.
        factors.push(...(sg?.diffuseFactor??mr?.baseColorFactor??[1,1,1,1]),
            ...(sg?.specularFactor??[1,1,1]),sg?sg.glossinessFactor??1:mr?.roughnessFactor??1,
            ...(m.emissiveFactor??[0,0,0]),m.normalTexture?.scale??1,
            tex(sg?.diffuseTexture??mr?.baseColorTexture),tex(sg?.specularGlossinessTexture??mr?.metallicRoughnessTexture,!sg),
            tex(m.normalTexture,true),tex(m.emissiveTexture),
            sg?1:0,mr?.metallicFactor??1,transmission,m.alphaCutoff??0.5,mode,m.doubleSided?1:0,texSize,0)
        return {name:m.name,id:i,mode,sg:!!sg,emitter:Math.max(...(m.emissiveFactor??[0]))>=1}
    })
    check(factors.length===g.materials.length*24&&factors.every(Number.isFinite),'Invalid material factors')
    const primitives=g.meshes.flatMap((m,mesh)=>m.primitives.map(p=>({mesh,p})))
    const vertices=sum(primitives.map(({p})=>g.accessors[p.attributes.POSITION].count))
    const indices=sum(primitives.map(({p})=>g.accessors[p.indices??p.attributes.POSITION].count))
    // Structured float4 records keep Vulkan AS and Slang vertex pulling on one allocation.
    const vtx=new Float32Array(vertices*12),idx=new Uint32Array(indices)
    let vertex=0,first=0,repaired=0
    const mapping=g.meshes.map(()=>[] as number[])
    const meshes=primitives.map(({mesh,p},id)=>{
        check((p.mode??4)===4&&materials[p.material],'Invalid primitive at mesh '+mesh)
        const a=p.attributes,n=g.accessors[a.POSITION].count
        const P=get(a.POSITION,'VEC3'),N=get(a.NORMAL,'VEC3'),UV=get(a.TEXCOORD_0,'VEC2')
        const T=a.TANGENT===undefined?new Float32Array(n*4):get(a.TANGENT,'VEC4',true) as Float32Array
        const I=p.indices!==undefined?get(p.indices,'SCALAR'):Uint32Array.from(seq(n))
        check(I.length%3===0&&I.every(i=>i<n)&&N.length===3*n&&T.length===4*n&&UV.length===2*n,'Invalid indices or attributes at mesh '+mesh)
        repaired+=repairTangents(P,N,UV,I,T)
        const lo=[Infinity,Infinity,Infinity],hi=lo.map(x=>-x)
        for(let i=0;i<n;i++){
            const offset=(vertex+i)*12
            for(let k=0;k<3;k++){
                const x=P[3*i+k]
                lo[k]=Math.min(lo[k],x);hi[k]=Math.max(hi[k],x)
                vtx[offset+k]=x;vtx[offset+4+k]=N[3*i+k]
            }
            vtx[offset+3]=UV[2*i];vtx[offset+7]=UV[2*i+1]
            for(let k=0;k<4;k++)vtx[offset+8+k]=T[4*i+k]
        }
        idx.set(I,first)
        const entry={vertex,first,count:I.length,vertices:n,material:p.material,mode:materials[p.material].mode,lo,hi}
        vertex+=n;first+=I.length;mapping[mesh].push(id)
        return entry
    })
    const instances:{node:number,mesh:number,transform:Vec,center:Vec,extent:Vec,sign:number,normal:Vec}[]=[]
    const lamps:number[]=[],lights:unknown[]=[],cameras:unknown[]=[],seen=new Set<number>()
    let sun:Vec=[]
    function visit(id:number,parent:Vec){
        check(!seen.has(id)&&g.nodes[id],'Repeated or missing node '+id)
        seen.add(id)
        const node=g.nodes[id],world=product(parent,local(node)),r=rows(world),p=pos(world)
        const co=seq(3).map(i=>cross(r[(i+1)%3],r[(i+2)%3])),det=dot(co[0],r[0])
        check(Number.isFinite(det)&&Math.abs(det)>1e-16,'Singular node '+id+' '+node.name)
        const fwd=norm(r.map(v=>-v[2]))
        if(node.camera!==undefined)cameras.push({id,p,fwd})
        const l=node.extensions?.KHR_lights_punctual
        if(l){
            const light=g.extensions!.KHR_lights_punctual!.lights[l.light]
            if(light.type==='directional')sun=[...fwd.map(v=>-v),light.intensity]
            else {
                check(light.type==='point','Unsupported local light '+light.type)
                lamps.push(...p,light.range??1000,...(light.color??[1,1,1]),light.intensity)
            }
            lights.push({id,p,...light})
        }
        if(node.mesh!==undefined)for(const mesh of mapping[node.mesh]){
            const {lo,hi}=meshes[mesh]
            const c=hi.map((v,k)=>(v+lo[k])/2),e=hi.map((v,k)=>(v-lo[k])/2)
            const center=r.map((v,k)=>dot(c,v)+p[k]),extent=r.map(v=>dot(e,v.map(Math.abs)))
            instances.push({node:id,mesh,transform:world.slice(0,12),center,extent,sign:Math.sign(det),
                normal:co.flatMap(v=>[...v.map(x=>x/det),0])})
        }
        for(const child of node.children??[])visit(child,world)
    }
    for(const id of g.scenes[g.scene??0].nodes)visit(id,unit)
    instances.sort((a,b)=>meshes[a.mesh].mode-meshes[b.mesh].mode||a.mesh-b.mesh)
    const rowsGPU:number[]=[],u32=new Uint32Array(instances.length*36)
    const meta=instances.map(({node,mesh,transform,center,extent,normal,sign},i)=>{
        const m=meshes[mesh]
        rowsGPU.push(...transform,...normal,...center,sign,...extent,m.mode,0,0,0,0)
        u32.set([m.vertex,m.first,m.count,m.material],36*i+32)
        // Some mesh lights enclose a glTF point light. Keep the shell
        // visible to GI and reflections but exclude it from local shadows.
        const rayMask=m.mode===3?2:m.mode===2?4:materials[m.material].emitter?8:1
        return {node,mesh,transform,center,extent,rayMask}
    })
    const f32=new Float32Array(rowsGPU)
    for(let i=0;i<instances.length;i++)u32.set(new Uint32Array(f32.buffer,i*144,32),36*i)
    mkdirSync(out,{recursive:true})
    const importedLights=lamps.length/8
    for(const l of practicals)lamps.push(...l.p,l.range,...l.color,l.intensity)
    const {volumes,count:probes}=volumeLayout()
    const files=Object.entries({volumes,vertices:vtx,indices:idx,objects:u32,materials:new Float32Array(factors),
        lights:new Float32Array(lamps),lightGrid:lightGrid(lamps),noise:blueNoise()}).map(([name,data])=>{
        writeFileSync(join(out,name+'.bin'),data)
        return {name,bytes:data.byteLength,sha256:createHash('sha256').update(data).digest('hex')}
    })
    const groups=[0,1,2,3].map(mode=>instances.filter(o=>meshes[o.mesh].mode===mode).length)
    const stats={probes,nodes:seen.size,meshes:meshes.length,vertices,repaired,uniqueTriangles:indices/3,instances:meta.length,
        triangles:sum(meta.map(o=>meshes[o.mesh].count))/3,groups,negative:instances.filter(o=>o.sign<0).length,
        textures:textures.length,textureBytes:sum(textures.map(t=>t.bytes)),materials:materials.length,
        specGloss:materials.filter(m=>m.sg).length,lights:lights.length,importedLights,pointLights:lamps.length/8}
    writeFileSync(join(out,'scene.json'),JSON.stringify({version:1,stats,sun,cameras,lights,practicals,files,meshes,instances:meta,materials,textures}))
    console.log({stats,sun,cameras,files:files.map(f=>f.bytes)})
}
if(process.argv[1]&&import.meta.url===pathToFileURL(process.argv[1]).href)convert(process.argv[2],process.argv[3])
