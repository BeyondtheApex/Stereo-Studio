// Tileable, linear data fields. All positions use texel centres. Mip tails
// have separate files so the reader never needs to load a skipped level.
import {mkdirSync, writeFileSync} from 'node:fs'
import {join} from 'node:path'

export function hash(x:number,y:number,z:number,seed:number):number {
    let k=(seed^Math.imul(x,1597334677)^Math.imul(y,3812015801)^Math.imul(z,2798796415))>>>0
    k=Math.imul(k^(k>>>16),0x7feb352d)
    k=Math.imul(k^(k>>>15),0x846ca68b)
    return ((k^(k>>>16))>>>0)/4294967296
}
const mix=(a:number,b:number,k:number)=>a+k*(b-a)
const smooth=(x:number)=>x*x*x*(x*(6*x-15)+10)
const byte=(x:number)=>Math.round(Math.max(0,Math.min(1,x))*255)

function lattice(x:number,y:number,z:number,n:number,seed:number){
    x*=n;y*=n;z*=n
    const i=Math.floor(x),j=Math.floor(y),k=Math.floor(z)
    const u=smooth(x-i),v=smooth(y-j),w=smooth(z-k),mask=n-1
    const a=i&mask,b=(i+1)&mask,c=j&mask,d=(j+1)&mask,e=k&mask,f=(k+1)&mask
    return mix(mix(mix(hash(a,c,e,seed),hash(b,c,e,seed),u),mix(hash(a,d,e,seed),hash(b,d,e,seed),u),v),
               mix(mix(hash(a,c,f,seed),hash(b,c,f,seed),u),mix(hash(a,d,f,seed),hash(b,d,f,seed),u),v),w)
}
function cells(x:number,y:number,z:number,n:number,seed:number) {
    x*=n;y*=n;z*=n
    const i=Math.floor(x),j=Math.floor(y),k=Math.floor(z),m=n-1
    let s=1.5
    for(let c=k-1;c<=k+1;c++)for(let b=j-1;b<=j+1;b++)for(let a=i-1;a<=i+1;a++){
        const u=a& m,v=b& m,w=c& m
        const dx=x-a-.1-.8*hash(u,v,w,seed)
        const dy=y-b-.1-.8*hash(u,v,w,seed+93)
        const dz=z-c-.1-.8*hash(u,v,w,seed+541)
        s=Math.min(s,dx*dx+dy*dy+dz*dz)
    }
    return 1-Math.sqrt(s)
}
function mipChain(dir:string,name:string,width:number,depth:number,field:Uint8Array){
    let w=width,d=depth,mips=0
    for(;;){
        writeFileSync(join(dir,name+'-'+mips+'.bin'),field)
        mips++
        if(w===1)break
        const next=new Uint8Array(w*w*Math.max(1,d>>1))
        const zCount=d>1?2:1
        for(let z=0;z<d;z+=zCount)for(let y=0;y<w;y+=2)for(let x=0;x<w;x+=2){
            for(let channel=0;channel<4;channel++){
                let t=0
                for(let k=z;k<z+zCount;k++)for(let j=y;j<y+2;j++){
                    const a=4*(x+w*(j+k*w))+channel
                    t+=field[a]!+field[a+4]!
                }
                next[4*((x>>1)+(w>>1)*((y>>1)+(w>>1)*(z>>1)))+channel]=Math.round(t/(4*zCount))
            }
        }
        field=next;w>>=1;d=Math.max(1,d>>1)
    }
    return {width,height:width,...(depth>1?{depth}:{}),mips}
}
function shape(dir:string,seed:number){
    const n=128, field=new Uint8Array(n**3*4)
    let at=0
    for(let z=0;z<n;z++)for(let y=0;y<n;y++)for(let x=0;x<n;x++){
        const a=(x+.5)/n,b=(y+.5)/n,c=(z+.5)/n
        const f=.57*lattice(a,b,c,4,seed)+.26*lattice(a,b,c,8,seed+1)
             +.12*lattice(a,b,c,16,seed+2)+.05*lattice(a,b,c,32,seed+3)
        const l=cells(a,b,c,4,seed+12),m=cells(a,b,c,8,seed+19)
        const h=cells(a,b,c,16,seed+29),q=cells(a,b,c,32,seed+31)
        const blob=.65*l+.25*m+.1*h
        field[at++]=byte(.5+1.18*(f-.5)+.62*(blob-.5))
        field[at++]=byte(.62*m+.28*h+.1*q)
        field[at++]=byte(.66*h+.34*q)
        field[at++]=byte(.55*lattice(a,b,c,8,seed+46)+.3*lattice(a,b,c,16,seed+77)+.15*q)
    }
    return mipChain(dir,'shape',n,n,field)
}
function weather(dir:string,seed:number){
    const n=2048, field=new Uint8Array(n*n*4)
    function fbm(x:number,y:number,s:number,start:number,count:number,falloff:number){
        let a=1,f=0,weight=0
        for(let i=0;i<count;i++){
            f+=(lattice(x,y,0,start<<i,s+i)-.5)*a
            weight+=a;a*=falloff
        }
        return f/weight
    }
    let p=0
    for(let y=0;y<n;y++)for(let x=0;x<n;x++){
        const u=(x+.5)/n,v=(y+.5)/n
        const dx=fbm(u,v,seed+29,4,6,.52),dy=fbm(u,v,seed+47,4,6,.52)
        const a=u+.205*dx,b=v+.166*dy
        const c=fbm(a,b,seed+77,4,7,.65),d=fbm(a,b,seed+123,8,7,.63)
        const m=a+.053*d,l=b+.075*c
        const hi=fbm(m,l,seed+7,32,6,.71)
        field[p++]=byte(.5+1.26*c+.43*hi)
        field[p++]=byte(.5+1.34*d+.5*hi)
        field[p++]=byte(.5+1.75*fbm(2*m,5*l,seed+156,8,6,.68))
        field[p++]=byte(.5+1.65*hi)
    }
    return mipChain(dir,'weather',n,1,field)
}
function paint(dir:string,seed:number){
    const n=1024,field=new Uint8Array(n*n*4)
    let p=0
    for(let y=0;y<n;y++)for(let x=0;x<n;x++){
        const u=(x+.5)/n,v=(y+.5)/n
        const grain=hash(x,y,0,seed)-.5
        const scale=lattice(u,v,0,4,seed+1)*.49+lattice(u,v,0,8,seed+5)*.28
              +lattice(u,v,0,16,seed+2)*.15+lattice(u,v,0,32,seed+3)*.08
        const scratch=lattice(4*u,v,0,128,seed+12)
        const dirt=.42*lattice(u,v,0,64,seed+8)+.28*lattice(u,v,0,256,seed+11)+.3*scratch
        field[p++]=byte(scale)
        field[p++]=byte(dirt+.2*grain)
        field[p++]=byte(.5+.36*grain+.18*(scratch-.5))
        field[p++]=byte(.5+.36*(hash(x,y,3,seed)-.5)+.18*(dirt-.5))
    }
    return mipChain(dir,'paint',n,1,field)
}

const dir=process.argv[2]!, seed=Number(process.argv[3]??1471)
mkdirSync(dir,{recursive:true})
const fields={shape:shape(dir,seed),weather:weather(dir,seed),paint:paint(dir,seed)}
writeFileSync(join(dir,'fields.json'),JSON.stringify({seed,fields},null,2))
console.log(fields)
