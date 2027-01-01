// Rebuild the animation-only glTF from authored poses. No imported files,
// binary tools or JS runtime on the player are needed.
import {writeFileSync} from 'node:fs'

const X=[1,0,0],Y=[0,1,0],Z=[0,0,1],I=[0,0,0,1]
const norm=v=>v.map(x=>x/Math.hypot(...v))
const turn=([x,y,z],angle)=>[x*Math.sin(angle/2),y*Math.sin(angle/2),z*Math.sin(angle/2),Math.cos(angle/2)]
const inverse=([x,y,z,w])=>[-x,-y,-z,w]
const mul=([a,b,c,d],[e,f,g,h])=>[d*e+a*h+b*g-c*f,d*f+b*h+c*e-a*g,d*g+c*h+a*f-b*e,d*h-a*e-b*f-c*g]
function arc(from,to) {
    const [a,b,c]=norm(from),[e,f,g]=norm(to)
    return norm([b*g-c*f,c*e-a*g,a*f-b*e,1+a*e+b*f+c*g])
}
const gltf={
    asset:{version:'2.0',generator:'Studio motion library, authored gestures and travel tests'},
    scene:0,scenes:[{nodes:[0]}],nodes:[],animations:[],accessors:[],bufferViews:[]
}
const basis=[],bytes=[]
let offset=0
function bone(name,parent,translation,rotation=I) {
    const i=gltf.nodes.length
    gltf.nodes.push({name,translation,rotation})
    if(parent!==null)(gltf.nodes[parent].children??=[]).push(i)
    basis.push(parent===null?I:mul(basis[parent],rotation))
    return i
}
function channelData(values,width) {
    const array=values.flat()
    const buf=Buffer.alloc(array.length*4)
    array.forEach((v,i)=>buf.writeFloatLE(v,4*i))
    const i=gltf.accessors.length
    gltf.bufferViews.push({buffer:0,byteOffset:offset,byteLength:buf.length})
    offset+=buf.length
    bytes.push(buf)
    const type=width===1?'SCALAR':'VEC'+width
    gltf.accessors.push({bufferView:i,componentType:5126,type,count:array.length/width,
        ...(width===1?{min:[Math.min(...array)],max:[Math.max(...array)]}:{})})
    return i
}
function clip(name) {
    const seq={name,samplers:[],channels:[]}
    gltf.animations.push(seq)
    return (node,keys,path='rotation',interpolation='LINEAR')=>{
        const input=channelData(keys.map(([t])=>t),1)
        const frames=keys.flatMap(([,delta])=>{
            const q=path==='rotation'?
                mul(gltf.nodes[node].rotation,mul(inverse(basis[node]),mul(delta,basis[node]))):delta
            const zero=q.map(()=>0)
            return interpolation==='CUBICSPLINE'?[zero,q,zero]:[q]
        })
        const output=channelData(frames,path==='rotation'?4:3)
        const sampler=seq.samplers.length
        seq.samplers.push({input,output,interpolation})
        seq.channels.push({sampler,target:{node,path}})
    }
}
// Deliberately use another forward direction, namespace, bone names and roll.
// The neutral limb lengths are independent of the destination avatars.
const base=bone('Travel',null,[0,0,0],turn(Y,-.45))
const root=bone('Pelvis',base,[0,.93,0],turn(Y,.13))
const chest=bone('Chest',root,[0,.31,0],turn(Y,-.13))
const head=bone('Studio:Head',chest,[0,.18,0],turn(X,.17))
const neck=bone('Studio:neck',chest,[0,.11,0])
const upper=bone('UpperArm.R',chest,[-.178,0,0],turn(Z,.64))
const elbow=bone('LowerArm.R',upper,[-.184,-.098,0],turn(Y,-.77))
const wrist=bone('Wrist.R',elbow,[-.18,-.10,0],turn(X,.35))
bone('UpperArm.L',chest,[.178,0,0],turn(Z,-.64))
const wave=clip('wave')
const armQ=arc([-.085,-.19,0],[-.137,-.093,.13])
const foreQ=arc([-.115,-.17,.04],[-.022,.188,.086])
wave(upper,[[0,I],[.13,turn(X,-.12)],[.48,armQ],[.64,mul(turn(Y,.055),armQ)],
    [1.53,mul(turn(Y,-.025),armQ)],[1.79,armQ],[2.19,turn(X,-.12)],[2.38,I]])
wave(elbow,[[0,I],[.09,turn(X,-.28)],[.44,mul(inverse(armQ),foreQ)],
    ...[.59,.84,1.09,1.34,1.59].map((t,i)=>[t,mul(inverse(armQ),mul(turn(Z,i%2?-.17:.15),foreQ))]),
    [1.78,mul(inverse(armQ),foreQ)],[2.18,turn(X,-.31)],[2.38,I]])
wave(wrist,[[0,I],[.41,turn(Z,.08)],...[.63,.88,1.13,1.38,1.63].map((t,i)=>
    [t,mul(turn(Z,i%2?-.23:.185),turn(Y,.23))]),[1.88,turn(Z,-.07)],[2.38,I]])
wave(head,[[0,I],[.54,turn(Z,.07)],[1.46,turn(Z,.04)],[2.38,I]],'rotation','CUBICSPLINE')
const offer=clip('offer')
const armOut=arc([-.085,-.19,0],[-.095,-.134,.14])
const palmOut=arc([-.115,-.17,.04],[.071,.011,.195])
for(const [joint,value] of [[upper,armOut],[elbow,mul(inverse(armOut),palmOut)],[wrist,turn(Y,-.83)]])
    offer(joint,[[0,I],[.59,value],[1.31,value],[1.96,I]],'rotation','CUBICSPLINE')
const nod=clip('nod')
nod(head,[[0,I],[.31,turn(X,.22)],[.64,turn(X,-.04)],[.92,I]],'rotation','CUBICSPLINE')
nod(neck,[[0,I],[.15,turn(X,.02)],[.49,I]],'rotation','STEP')
// A separate root-only track. This lets a walking or turning lower-body
// layer, or an authored IK score, provide the foot contacts independently.
for(const [name,yaw] of [['advance',0],['quarterTurn',Math.PI/2]]) {
    const act=clip(name)
    act(root,[[.25,[0,.93,0]],[.75,[0,.965,.5]],[1.25,[0,.93,1]]],'translation')
    act(root,[[.25,I],[1.25,turn(Y,yaw)]])
}
gltf.buffers=[{byteLength:offset,uri:'data:application/octet-stream;base64,'+Buffer.concat(bytes).toString('base64')}]
writeFileSync(new URL('../../assets/characters/gestures.gltf',import.meta.url),JSON.stringify(gltf,null,2)+'\n')
