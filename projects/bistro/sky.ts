// Offline equirectangular sky. Store radiance, cosine-weighted irradiance / pi,
// GGX-prefiltered levels and the two DFG coefficients in linear half float.
import {createHash} from 'node:crypto'
import {writeFileSync} from 'node:fs'
import {join} from 'node:path'
const pi=Math.PI
const radical=(i:number)=>{
    let w=.5,x=0
    for(;i;i>>=1,w*=.5)x+=w*(i&1)
    return x
}
import {sun} from './views.ts'
export function environment(dir:string){
    const width=256,height=128
    const sky=new Float32Array(width*height*4)
    function radiance(x:number,y:number,z:number){
        const horizon=Math.pow(Math.max(0,1-Math.max(0,y)),3)
        const glow=Math.pow(Math.max(0,x*sun[0]+y*sun[1]+z*sun[2]),28)
        const fade=Math.max(0,Math.min(1,.98+y*4))
        return [.19,.154,.137].map((v,k)=>v*(1-fade)+fade*
            ([.19,.405,.82][k]+[.95,.89,.74][k]*horizon+[2.3,1.64,1.16][k]*glow))
    }
    function each(w:number,h:number,f:(i:number,x:number,y:number,z:number)=>void){
        for(let v=0;v<h;v++){
            const b=(v+.5)/h*pi,r=Math.sin(b)
            for(let u=0;u<w;u++){
                const a=((u+.5)/w-.5)*2*pi
                f(4*(v*w+u),r*Math.cos(a),Math.cos(b),r*Math.sin(a))
            }
        }
    }
    each(width,height,(i,x,y,z)=>sky.set([...radiance(x,y,z),1],i))
    const levels=[sky]
    function convolve(w:number,h:number,rough:number,count:number){
        const dst=new Float32Array(w*h*4),samples=[]
        for(let i=0;i<count;i++){
            const u=(i+.5)/count,a=radical(i)*2*pi
            const c=rough<0?Math.sqrt(1-u):2*(1-u)/(1+(rough**4-1)*u)-1
            if(c<=0)continue
            const s=Math.sqrt(1-c*c)
            samples.push({x:s*Math.cos(a),y:s*Math.sin(a),z:c,weight:rough<0?1:c})
        }
        each(w,h,(i,x,y,z)=>{
            const inv=1/Math.sqrt(x*x+z*z),tx=z*inv,tz=-x*inv
            let r=0,g=0,b=0,total=0
            for(const s of samples){
                const X=tx*s.x+y*tz*s.y+x*s.z,Z=tz*s.x-y*tx*s.y+z*s.z,Y=(z*tx-x*tz)*s.y+y*s.z
                const u=(Math.floor((Math.atan2(Z,X)/(2*pi)+.5)*width)+width)%width
                const v=Math.min(height-1,Math.floor(Math.acos(Math.max(-1,Math.min(1,Y)))/pi*height))
                const j=4*(v*width+u)
                total+=s.weight;r+=s.weight*sky[j];g+=s.weight*sky[j+1];b+=s.weight*sky[j+2]
            }
            dst.set([r/total,g/total,b/total,1],i)
        })
        return dst
    }
    for(let i=1;i<=6;i++)levels.push(convolve(width>>i,height>>i,i/6,512))
    const lut=new Float32Array(128*128*4)
    for(let y=0;y<128;y++)for(let x=0;x<128;x++){
        let a=0,b=0
        const nv=(x+.5)/128,alpha=((y+.5)/128)**2,vx=Math.sqrt(1-nv*nv)
        const smith=(n:number)=>2*n/(n+Math.sqrt(n*n*(1-alpha*alpha)+alpha*alpha))
        for(let i=0;i<512;i++){
            const u=(i+.5)/512,c=Math.sqrt((1-u)/(1+(alpha*alpha-1)*u))
            const vh=vx*Math.sqrt(1-c*c)*Math.cos(2*pi*radical(i))+nv*c
            const nl=2*c*vh-nv
            if(nl<=0)continue
            const vis=smith(nv)*smith(nl)*vh/(c*nv),f=(1-vh)**5
            a+=(1-f)*vis;b+=f*vis
        }
        lut.set([a/512,b/512,0,1],4*(y*128+x))
    }
    const files:{name:string,bytes:number,sha256:string}[]=[]
    const save=(name:string,v:Float32Array[])=>{
        const data=Buffer.concat(v.map(a=>Buffer.from(new Float16Array(a).buffer)))
        writeFileSync(join(dir,name+'.bin'),data)
        files.push({name,bytes:data.length,sha256:createHash('sha256').update(data).digest('hex')})
    }
    save('sky',levels);save('irradiance',[convolve(64,32,-1,1024)]);save('dfg',[lut])
    writeFileSync(join(dir,'lighting.json'),JSON.stringify({sun,files}))
}
environment(process.argv[2])
