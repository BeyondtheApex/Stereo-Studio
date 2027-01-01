import {readFileSync,writeFileSync} from 'node:fs'
import {views,pose,lens,sun} from './views.ts'
const norm=(a:number[])=>a.map(x=>x/Math.hypot(...a))
const radical=(i:number,b:number)=>{
    let f=1,x=0
    for(;i>0;i=Math.floor(i/b)){f/=b;x+=f*(i%b)}
    return x-.5
}
const c=JSON.parse(readFileSync(process.argv[2],'utf8'))
if(!Number.isSafeInteger(c.flags)||c.flags<0||c.flags>0xffffff)throw Error('Frame flag overflow')
const viewList:{id:string,offset:number}[]=c.views??views(c.vr),w=c.width,h=c.height,values:number[]=[]
const near=lens.near,far=lens.far,tan=Math.tan(lens.fov/2)
const pathLength=Math.max(1,c.frames-c.warmup-1)
function at(i:number){
    const cut=c.cut!==undefined&&i>=c.cut
    const t=c.freeze??Math.min(1,Math.max(0,(i-c.warmup)/pathLength))
    const [p,target]=pose(cut?c.after:c.camera,t)
    const dir=norm(target.map((x,j)=>x-p[j]))
    const right=norm([-dir[2],0,dir[0]])
    const up=[right[1]*dir[2]-right[2]*dir[1],right[2]*dir[0]-right[0]*dir[2],right[0]*dir[1]-right[1]*dir[0]]
    const sample=((cut?i-c.cut:i)%c.phases)+1
    // The binary pass takes the translation of the projected geometry.
    // The ray and G-buffer use the sample position, with opposite sign.
    const shift=c.fsr?-1:1
    const jitter=c.jitter?[shift*radical(sample,2),shift*radical(sample,3)]:[0,0]
    return {p,right,dir,up,jitter}
}
for(let i=0;i<c.frames;i++){
    const now=at(i),prev=i===c.cut?now:at(Math.max(0,i-1))
    const sequence=i>=c.cut?i-c.cut:i
    values.push(w,h,1/w,1/h, near,far,tan*w/h,tan, ...now.jitter,...prev.jitter,
        sequence,viewList.length,c.flags,c.exposure,...sun,c.radius,c.lightScale,c.bounces,c.rays)
    const fixed=now.p.every((x,k)=>x===prev.p[k]&&now.dir[k]===prev.dir[k])
    for(const {offset} of viewList)for(const a of [now,prev]){
        values.push(...a.p.map((v,k)=>v+a.right[k]*offset),fixed?1:0,...a.right,0,...a.up,0,...a.dir,0)
    }
}
if(values.some(v=>!Number.isFinite(v)))throw Error('Invalid frame parameters')
writeFileSync(process.argv[3],new Float32Array(values))
