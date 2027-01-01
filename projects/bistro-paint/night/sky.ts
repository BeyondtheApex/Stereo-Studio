// Linear HDR environment. The directional key is handled separately by the
// shadow pass. Only the broad glow enters the sky and reflection convolutions.
import { createHash } from "node:crypto"
import { readFileSync, writeFileSync } from "node:fs"
import { join } from "node:path"

const pi=Math.PI, tau=2*pi
const axis=[-.63,.71,.32]
const moon=axis.map(x=>x/Math.hypot(...axis))
const key=[...moon,.110]
const width=256, height=128
const dir=process.argv[2]
const files:{name:string,bytes:number,sha256:string}[]=[]
function publish(name:string, levels:Float32Array[]){
    const src=join(dir,name+".bin")
    const bytes=levels.length ? Buffer.concat(levels.map(v=>Buffer.from(new Float16Array(v).buffer))) : readFileSync(src)
    if (levels.length) writeFileSync(src,bytes)
    files.push({name,bytes:bytes.length,sha256:createHash("sha256").update(bytes).digest("hex")})
}
function sphere(w:number,h:number,fn:(i:number,x:number,y:number,z:number)=>void){
    for(let j=0;j<h;j++) {
        const polar=pi*(j+.5)/h, r=Math.sin(polar)
        for(let i=0;i<w;i++){
            const azimuth=tau*((i+.5)/w-.5)
            fn(4*(i+j*w),r*Math.cos(azimuth),Math.cos(polar),r*Math.sin(azimuth))
        }
    }
}
const sky=new Float32Array(width*height*4)
sphere(width,height,(i,x,y,z)=>{
    const d=Math.max(0,x*moon[0]!+y*moon[1]!+z*moon[2]!)
    const aureole=.038*d**9+.125*d**90+.34*d**650
    const band=Math.exp(-Math.max(0,y)*3.8)
    const city=Math.exp(-Math.abs(y)*12)*(.8+.2*Math.cos(4*Math.atan2(z,x)))
    const fade=Math.exp(11*Math.min(0,y))
    sky[i]=.012+fade*(-.005+.030*band+.030*city+.62*aureole)
    sky[i+1]=.010+fade*(.008+.065*band+.022*city+.84*aureole)
    sky[i+2]=.015+fade*(.044+.124*band+.016*city+aureole)
    sky[i+3]=1
})

// Cosine-weighted irradiance divided by pi, or a GGX lobe about the
// reflection vector. All levels sample the same unfiltered environment.
function prefilter(w:number,h:number,roughness:number, count:number){
    const pixels=new Float32Array(4*w*h)
    const kernel:number[]=[]
    let sum=0
    for(let k=0;k<count;k++){
        const u=(k+.5)/count, phi=k*2.399963229728653
        const cos=roughness<0 ? Math.sqrt(u) : 2*u/(u+(1-u)*roughness**4)-1
        if(cos<=0)continue
        const radius=Math.sqrt(1-cos*cos)
        const weight=roughness<0 ? 1 : cos
        kernel.push(radius*Math.cos(phi),radius*Math.sin(phi),cos,weight)
        sum+=weight
    }
    sphere(w,h,(i,x,y,z)=>{
        const r=Math.hypot(x,z), tx=-z/r,tz=x/r
        let R=0,G=0,B=0
        for(let k=0;k<kernel.length;k+=4){
            const a=kernel[k]!, b=kernel[k+1]!, c=kernel[k+2]!, weight=kernel[k+3]!
            const X=c*x+a*tx-b*y*tz, Y=c*y+b*r, Z=c*z+a*tz+b*y*tx
            const col=Math.floor(width*(.5+Math.atan2(Z,X)/tau))%width
            const row=Math.min(height-1,Math.floor(height*Math.acos(Math.min(1,Math.max(-1,Y)))/pi))
            const j=4*(row*width+col)
            R+=sky[j]!*weight; G+=sky[j+1]!*weight; B+=sky[j+2]!*weight
        }
        pixels.set([R/sum,G/sum,B/sum,1],i)
    })
    return pixels
}

const levels=[sky]
for(let mip=1;mip<=6;mip++)levels.push(prefilter(width>>mip,height>>mip,mip/6,512))
publish("sky",levels)
publish("irradiance",[prefilter(64,32,-1,1024)])
// The split-sum BRDF integral depends on roughness and angle only.
publish("dfg",[])
writeFileSync(join(dir,"lighting.json"),JSON.stringify({sun:key,period:"night",files}))
