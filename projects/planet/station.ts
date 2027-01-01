// Kestrel 07 atmospheric fractionator. Everything, including the pipework,
// handrails, hazard panels and non-emissive deck, lives in one moving frame.
// Each higher residency level only adds parts. The silhouette stays loaded.
import {writeFileSync,readFileSync} from 'node:fs'
import {join} from 'node:path'
import {meshes,vertices,indices,box,block,pipe,tank,pad,dish,ball,hoop,segments,
        type V,plus,sub,mul,unit,cross,up,tau,radial} from './mesh.ts'
import {shot} from './flight.ts'
import {channel} from './discharge.ts'

const [hull,steel,graphite,ochre,oxide,trim,glass,light,amber,red,chrome,deck,vent,blue,cyan,roof,black,runway]=
    [0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17] as const
const levels:number[][]=[[],[],[]]
// Each local emitter has a spherical influence, an optional spotlight axis
// and a finite radiating radius. The shader bins them per eye and tile.
const lamps:number[]=[]
function lamp(p:V,range:number,tint:V,power:number,radius:number,axis:V=[0,0,0],cone=-1){
    lamps.push(...p,range,...mul(tint,power),radius,...axis,cone)
}
const warm:V=[1,.45,.127],ivory:V=[1,.852,.651],cold:V=[.527,.779,1]
let detail=0
const at=(x:number,y:number,z:number):V=>[x,y,z]
const level=(n:number,f:()=>void)=>{const last=detail;detail=Math.max(n,detail);f();detail=last}
let random=2718281
const rand=()=>{random=(Math.imul(1664525,random)+1013904223)>>>0;return random/4294967296}
function part(mesh:number,p:V,s:V,mat:number,axis:V=up,rotation=0) {
    const y=unit(axis)
    const x=unit(cross(y,Math.abs(y[2])<.96?radial(rotation):[0,1,0]))
    const z=cross(x,y)
    const a=mul(x,s[0]),b=mul(y,s[1]),c=mul(z,s[2])
    const m=meshes[mesh]!
    if(mat===red)lamp(p,8,[1,.04,.006],1.34,.23,[0,0,0],-2)
    if(mat===amber&&p[1]<.65)lamp(plus(p,[0,.16,0]),3.8,warm,.46,.11)
    if(mat===runway&&p[2]>0&&random%3===0)lamp(plus(p,[0,.095,0]),1.54,warm,.154,.036)
    if(![...a,...b,...c,...p].every(Number.isFinite)||Math.min(...s)<=0)throw Error('Invalid part transform')
    levels[detail]!.push(a[0],b[0],c[0],p[0],a[1],b[1],c[1],p[1],a[2],b[2],c[2],p[2],
                        mat,rand(),detail,.5*Math.hypot(...s)*(mesh===box||mesh===block?1:2),
                        mesh,m.vertex,m.first,m.count)
}
const panel=(p:V,w:number,h:number,d:number,m:number,angle=0)=>part(box,p,[w,h,d],m,up,angle)
const body=(p:V,w:number,h:number,d:number,m:number,angle=0)=>part(block,p,[w,h,d],m,up,angle)
const cyl=(p:V,r:number,h:number,m:number,mesh=tank)=>part(mesh,p,[r,h,r],m)
function beam(a:V,b:V,w:number,m:number,solid=false){
    const d=sub(b,a)
    part(solid?box:pipe,mul(plus(a,b),.5),[w,Math.hypot(...d),w],m,d)
}
function cable(a:V,b:V,sag:number,w=.055){
    let prev=a
    for(let i=1;i<=9;i++){
        const t=i/9
        const c=plus(plus(a,mul(sub(b,a),t)),[0,-4*sag*t*(1-t),0])
        beam(prev,c,w,graphite);prev=c
    }
}
function rail(a:V,b:V,h=1.18){
    const d=sub(b,a),n=Math.ceil(Math.hypot(...d)/3.3)
    for(const y of [.5,h])beam(plus(a,[0,y,0]),plus(b,[0,y,0]),.042,y===h?ochre:steel)
    beam(plus(a,[0,.068,0]),plus(b,[0,.068,0]),.13,graphite,true)
    for(let i=0;i<=n;i++){
        const p=plus(a,mul(d,i/n))
        beam(p,plus(p,[0,h,0]),.047,steel)
    }
}
function number(p:V,n:number,h:number,m:number) {
    const text=n.toString().padStart(2,'0')
    for(let i=0;i<text.length;i++){
        const x=p[0]+(i-.5)*h*.78
        for(const j of segments[Number(text[i])]!){
            const high=j===0?1:j===3?-1:0
            if(j===0||j===3||j===6)panel([x,p[1]+.448*h*high,p[2]],.51*h,.104*h,.024,m)
            else panel([x+((j===1||j===2)?1:-1)*.26*h,p[1]+((j===1||j===5)?1:-1)*.223*h,p[2]],.108*h,.416*h,.024,m)
        }
    }
}
function beacon(p:V,s=1){
    cyl(plus(p,[0,.2*s,0]),.25*s,.4*s,steel,pipe)
    cyl(plus(p,[0,.56*s,0]),.18*s,.36*s,red,pipe)
}
function aerial(p:V,h:number){
    cyl(plus(p,[0,h*.5,0]),.015*h,h,trim,pipe)
    for(let i=0;i<3;i++)cyl(plus(p,[0,(.16+i*.315)*h,0]),.016*h,h*.14,oxide,pipe)
    beacon(plus(p,[0,h,0]),h*.039)
}
// Tapered four-leg derrick with service elevators and transverse braces.
function derrick(x:number,y:number,z:number,h:number,w:number,n:number,links=true){
    const joint=(i:number,j:number)=>plus(at(x,y+i*h/n,z),mul(radial((j+.5)*tau/4),(.71-.49*i/n)*w))
    body([x,y+2,z],w*1.22,5,w*1.18,graphite)
    cyl([x-.9,y+.44*h,z],w*.11,.88*h,steel)
    for(let i=0;i<n;i++){
        const m=i>n-3?oxide:i%5===0?trim:steel
        const width=w*(1-i/n*.67)
        for(let j=0;j<4;j++){
            const a=joint(i,j),b=joint(i,j+1),c=joint(i+1,j),d=joint(i+1,j+1)
            beam(a,c,.045*w,m,true)
            beam(a,b,.024*w,graphite,true)
            beam(a,d,.023*w,m,true)
            level(1,()=>beam(b,c,.018*w,m,true))
            if(i%3===1)level(1,()=>beam(a,plus(a,[0,.095*h/n,0]),.044*w,light,true))
        }
        if(i%3===0){
            body([x,y+i*h/n+.53,z],width*1.36,1.12,width*1.32,i%2?ochre:graphite)
            level(1,()=>panel([x,y+i*h/n+.12,z],width*1.4,.22,width*1.38,trim))
        }
    }
    body([x,y+h,z],.55*w,3,.6*w,trim)
    for(let i=0;i<n;i+=3){
        const a=joint(i,1),b=joint(i,2)
        const c=plus(mul(plus(a,b),.5),[0,1.2,-2.5])
        lamp(c,28,i%2?ivory:warm,169,.62,[0,1,0],.12)
        level(1,()=>panel(c,2.62,.23,.46,i%2?light:amber))
    }
    aerial([x,y+h+1.5,z],h*.15)
    level(1,()=>{
        for(let i=0;i<4;i++){
            const a=joint(n,i)
            beacon(plus(a,[0,1.6,0]),2)
            if(links)cable(a,plus(at(x,y,z),mul(radial((i+.5)*tau/4),w*1.65)),2.1,.085)
        }
        for(let i=0;i<4;i++)cyl([x+w*(.22+i*.072),y+h*.3,z],w*.028,h*.6,i%2?ochre:chrome,pipe)
    })
}
function collector(x:number,z:number,r:number,height:number,below:number){
    const top=height,mid=(top-below)*.5
    cyl([x,mid,z],r,height+below,blue)
    cyl([x,mid,z],r*.7,height+below+8,chrome)
    for(let i=0;i<8;i++){
        const y=top-5-i*(height+below)*.119
        cyl([x,y,z],r*1.16,4,graphite)
        cyl([x,y+2.4,z],r*1.23,.85,i%3===0?ochre:hull)
    }
    for(const a of [0,.32,.64]){
        const o=plus([x,-31,z],mul(radial((a+.5)*tau),r*1.37))
        lamp(o,57,a===0?warm:cold,240,.61,[0,-1,0],.42)
        level(1,()=>cyl(o,.81,.41,a===0?amber:light,pipe))
    }
    cyl([x,top,z],r*1.13,6,hull)
    cyl([x,top+2,z],r*1.03,5,steel)
    level(1,()=>{
        for(let j=0;j<10;j++){
            const a=j*tau/10,p=plus(at(x,mid,z),mul(radial(a),r))
            cyl(p,r*.088,height+below,j%3?chrome:ochre,pipe)
            for(let i=0;i<4;i++)cyl(plus(p,[0,(.375-i*.25)*(height+below),0]),r*.115,2.4,steel,pipe)
            beacon(plus(at(x,top+4.6,z),mul(radial(a),r*.88)),1.4)
        }
    })
}
function bridge(a:V,b:V,w:number,h:number,access=true){
    const delta=sub(b,a),length=Math.hypot(...delta)
    const normal=unit(cross(delta,up)),n=Math.ceil(length/14)
    const joint=(i:number,j:number,k:number)=>plus(plus(plus(a,mul(delta,i/n)),mul(normal,j*w*.49)),[0,k,0])
    const theta=Math.atan2(delta[0],delta[2])
    body(plus(mul(plus(a,b),.5),[0,-.7,0]),w,1.4,length,steel,theta)
    for(const j of [-1,1]){
        beam(joint(0,j,-h),joint(n,j,-h),.78,graphite,true)
        for(let i=0;i<n;i++){
            beam(joint(i,j,0),joint(i+1,j,-h),.44,trim,true)
            level(1,()=>beam(joint(i,j,-h),joint(i+1,j,0),.36,steel,true))
        }
        if(access)level(2,()=>rail(joint(0,j,0),joint(n,j,0)))
    }
    for(const j of [-.6,-.2,.2,.6])beam(joint(0,j,-h*.46),joint(n,j,-h*.46),1.05,j<0?ochre:chrome)
}
function crane(x:number,y:number,z:number,a:number,l:number){
    const p=(t:number,h:number,s=0)=>plus(plus(at(x,y+h,z),mul(radial(a),t)),mul(radial(a+tau/4),s))
    cyl(p(0,0),3.5,21,steel)
    body(p(0,11),8,5,9,ochre,a)
    panel(p(0,11),8.4,1.5,9.4,glass,a)
    for(const j of [-1,1]){
        beam(p(-4,13,j*2.4),p(2,29,j*2.4),.72,ochre,true)
        beam(p(5,13,j*2.4),p(2,29,j*2.4),.55,ochre,true)
        for(const h of [14,18])beam(p(-l*.32,h,j*2.4),p(l,h,j*2.4),.55,ochre,true)
        for(let i=-4;i<14;i++){
            const step=l/14
            beam(p(i*step,14+(i&1)*4,j*2.4),p((i+1)*step,18-(i&1)*4,j*2.4),.32,ochre,true)
        }
        for(const k of [-.3,.5,.98])beam(p(l*k,18,j*2.4),p(2,29,j*2.4),.11,graphite)
        beam(p(l*.93,14,j*.66),p(l*.93,-5,j*.66),.1,steel)
    }
    body(p(-l*.28,14),6,6,9,graphite,a)
    lamp(p(l*.91,13,0),41,ivory,360,.64,[0,-1,0],.69)
    panel(p(l*.91,13,0),2.72,.3,1.15,light,a)
    body(p(l*.93,-6),2.3,2,2,ochre,a)
    beacon(p(l,18.3,2.4),1.7)
}
function decks(x:number,z:number,w:number,d:number,y:number){
    for(const j of [-1,1]){
        const a=[x+j*.32*w,y-2,z-d*.511] as V
        lamp(a,22,warm,91,.59,[0,-1,0],.06)
        panel(a,5,.18,.29,amber)
    }
    for(let i=0;i<3;i++){
        const h=y-1.3-i*8.4
        body([x,h,z],w,2.6,d,i===1?trim:steel)
        body([x,h-4.2,z],w*.89,6.9,d*.91,i===2?blue:graphite)
        for(let j=0;j<10;j++){
            const px=x+w*((j+.5)/10-.5)
            panel([px,h-.1,z-d*.5],w*.072,.63,.4,j%3?hull:ochre)
            level(1,()=>{
                body([px,h-4.1,z-.47*d],w*.073,5,3,(j+i)%5?steel:ochre)
                panel([px,h-3,z-.47*d-1.51],w*.054,1.12,.2,vent)
                if((j+i)%2===0)panel([px,h-2,z-.48*d-1.12],w*.037,.15,.28,light)
            })
        }
    }
}
function turbine(x:number,y:number,z:number,r:number){
    cyl([x,y,z],r,.7*r,graphite)
    cyl([x,y+.3*r,z],r*1.07,.15*r,hull)
    cyl([x,y+.36*r,z],r*.94,.08*r,black)
    cyl([x,y+.45*r,z],r*.25,.22*r,steel)
    for(let j=0;j<18;j++){
        const a=j*tau/18
        panel(plus([x,y+.414*r,z],mul(radial(a),r*.59)),.1*r,.042*r,.68*r,steel,a+.24)
    }
}
function processDeck(x:number,z:number,s:number){
    decks(x,z,s*1.2,s,-6)
    for(const j of [-1,1])collector(x+j*s*.32,z,s*.133,14+j*7,570)
    for(let i=0;i<5;i++){
        const a=at(x+(i-2)*s*.177,1.4,z-.32*s)
        cyl(a,s*.07,14,trim)
        cyl(plus(a,[0,3,0]),s*.073,2.1,i===3?oxide:ochre)
        level(1,()=>{
            turbine(a[0],8.6,a[2],s*.05)
            beam(plus(a,[0,8.5,0]),plus(a,[0,8.5,s*.2]),.49,chrome)
            beam(plus(a,[0,8.5,s*.2]),plus(a,[0,-6.5,s*.2]),.49,chrome)
        })
    }
}

function controlTower(x:number,z:number){
    const p=(a:number,b:number,c:number)=>at(x+a,b,z+c)
    body(p(0,19,0),13.6,48,15,blue)
    body(p(-6,20,-4),4,56,8,trim)
    body(p(0,21,-6),9,43,6,hull)
    for(let i=0;i<4;i++){
        body(p(0,5+8*i,0),18,1.4,18,steel)
        panel(p(0,5.8+8*i,-9.18),7.5,.18,.2,cyan)
    }
    for(let i=0;i<8;i++){
        const a=tau*i/8
        const d=radial(a)
        beam(plus(p(0,32,0),mul(d,6)),plus(p(0,39,0),mul(d,14)),.88,hull,true)
    }
    for(const [y,r,h,m] of [[39,14.8,2,graphite],[41,16.1,2,trim],[42.4,15,.8,steel],
        [45.3,14.2,5.5,glass],[48.2,16.4,.5,black],[49.2,16.7,1.6,hull],[50.4,12,.9,graphite],
        [52.4,9.8,3.2,trim],[54.4,9.5,.7,steel]] as const)cyl(p(0,y,0),r,h,m,pad)
    for(let i=0;i<16;i++){
        const a=tau*i/16,d=radial(a)
        beam(plus(p(0,42.4,0),mul(d,14.1)),plus(p(0,48,0),mul(d,15.2)),.45,steel,true)
        const to=(h:number,r:number)=>plus(p(0,h,0),mul(radial(a+tau/32),r))
        level(1,()=>{
            panel(to(47.84,14.67),4.84,.14,.19,i%4?light:amber,a+tau/32)
            panel(to(42.54,14.17),5,.17,.18,black,a+tau/32)
            panel(to(40.92,15.84),5.7,.22,.16,ochre,a+tau/32)
            if(!(i%4))beacon(to(50,15),1.4)
            if(i%2)lamp(to(47.2,15.24),9,ivory,8,.52,[0,-1,0],.3)
            for(let k=0;k<3;k++){
                const v=plus(to(45.1,14.04),mul(radial(a+tau/32+tau/4),(k-1)*1.46))
                panel(v,1.39,2.69,.085,k===1&&i%2?light:glass,a+tau/32)
            }
        })
    }
    part(ball,p(0,56,0),[4.8,4.8,4.8],trim)
    for(let j=0;j<4;j++)aerial(p(-7+j*4.3,54,4.2),j%2?14:26)
    level(1,()=>{
        number(p(0,34,-9.1),7,4.8,graphite)
        for(let j=0;j<8;j++)cyl(p(6.9,17,(j-3.5)*1.61),.48,43,j%4?chrome:ochre,pipe)
    })
}
function terminal(){
    decks(4,87,111,72,0)
    for(const x of [-14,-7,0,7,14])lamp([x,14.45,59.6],21,ivory,78,.47,[0,-1,0],.35)
    for(const j of [-1,1]){
        lamp([j*18.42,5.4,59.04],11,warm,21,.19)
        lamp([j*28,16.6,57.1],20,cold,114,.33,[0,-1,0],.18)
        lamp([j*8.77,.23,41.65],8,warm,3,.144)
        panel([j*27.65,16.89,57.16],3,.25,.98,steel)
        panel([j*27.65,16.72,57.16],2.74,.13,.69,light)
    }
    body([0,8,79],58,16,33,hull)
    body([0,16,80],60,2.4,37,steel)
    body([0,8,62],42,15,1.6,graphite)
    body([0,6.27,61.2],34,12.5,.45,blue)
    panel([0,13.48,61.1],35,1.4,.78,ochre)
    for(const j of [-1,1]){
        body([j*19.7,7,60.95],2.3,15,5,trim)
        body([j*22.6,8,62.5],3.5,17.9,7.1,steel)
        body([j*27.8,8,62.7],6.2,18,5.8,trim)
        body([j*15.8,18.4,81],15.5,3.2,23,blue)
        panel([j*15.8,18.2,69.6],14.6,1.2,.44,vent)
        level(1,()=>{
            panel([j*17.52,6.05,60.8],.23,11.4,.32,amber)
            for(let k=0;k<4;k++)panel([j*19.7,1.3+k*3.7,58.4],2.41,.9,.21,graphite)
            for(let k=0;k<8;k++)panel([j*26.8,9.2+k*.41,59.73],3.7,.23,.38,vent)
            for(let k=0;k<3;k++)turbine(j*15.8,20.6,74+k*6.5,3.03)
            aerial([j*27,17,80],11)
            rail([j*28,17.2,62],[j*2,17.2,62])
        })
        level(2,()=>{
            for(let k=0;k<12;k++)panel([j*8.51,k+1,60.95],16.89,.06,.15,graphite)
            for(let k=0;k<8;k++)panel([j*(1+k*2.2),13.8,60.71],1.62,.07,.08,graphite)
            for(let k=0;k<6;k++)panel([j*(2+k*2.37),9.5,60.89],1.9,.87,.13,glass)
            for(let k=0;k<5;k++){
                panel([j*(2+k*3.46),14.8,60.95],2.85,.45,.63,black)
                panel([j*(2+k*3.46),14.8,60.6],2.62,.199,.26,light)
            }
            for(let k=0;k<3;k++)beam([j*(23+k*.55),0,58.65],[j*(23+k*.55),16,58.65],.18,k?chrome:ochre)
            number([j*27.3,5.75,59.63],7,4,blue)
        })
    }
    level(1,()=>{
        panel([0,6.2,60.96],.18,12.3,.22,black)
        number([0,6.05,60.79],7,5.34,trim)
    })
}
function landing(){
    cyl([0,-4.2,0],40,8,graphite,pad)
    cyl([0,-.3,0],39.4,.6,deck,pad)
    cyl([0,-3,0],40.2,.44,ochre,pad)
    cyl([0,-1.55,0],40.17,.7,hull,pad)
    cyl([0,-9.85,0],33,4,steel,pad)
    cyl([0,-20,0],24,18,blue,pad)
    collector(0,0,11,-30,460)
    for(let i=0;i<16;i++){
        const a=(i+.5)*tau/16
        const p=(r:number,h:number,l=0)=>plus(mul(radial(a),r),plus(mul(radial(a+tau/4),l),[0,h,0]))
        beam(p(18,-26),p(38,-8),1.17,trim,true)
        panel(p(39.37,-1.15),14.96,.66,.92,steel,a)
        level(1,()=>{
            panel(p(39.43,-1.15),8.22,.34,.98,i%4!==2?light:amber,a)
            for(const j of [-1,1]){
                beam(p(21,-27),p(38,-6,j*5),.49,ochre)
                panel(p(39.51,-4.92,j*4.5),4.7,3.92,1.62,i%2?blue:trim,a)
            }
            if(i!==0&&i!==15&&i!==7&&i!==8){
                for(const j of [-1,1]){
                    panel(p(37.65,.18,j*6.9),.68,.36,.84,graphite,a)
                    panel(p(37.65,.41,j*6.9),.48,.14,.64,amber,a)
                }
            }
        })
        level(2,()=>{
            if(i>0&&i<15&&i!==7&&i!==8){
                rail(p(38.23,.012,-7.36),p(38.23,.012,7.36))
                if(i%3===2){
                    lamp(p(36.3,4.19),21,ivory,68,.27,unit(plus(mul(radial(a),-1),[0,-.55,0])),.1)
                    const q=p(37.34,0)
                    cyl(plus(q,[0,2.2,0]),.12,4.4,steel,pipe)
                    body(plus(q,[0,4.35,0]),1.42,.6,.62,graphite,a)
                    panel(p(36.992,4.36),1.24,.36,.06,light,a)
                }
            }
            for(let j=-2;j<=2;j++){
                panel(p(32.1,.012,j*2.4),1.58,.024,.59,steel,a)
                panel(p(32.1,.027,j*2.4),1.42,.008,.36,runway,a)
            }
        })
    }
    bridge([0,0,36],[0,0,52],21,5)
    // The bridge is recessed over the rim to avoid any coplanar overlap.
    level(2,()=>{
        for(let i=0;i<8;i++)for(const j of [-1,1]){
            panel([j*8.85,.018,38+i*2],.31,.036,1.5,amber)
            panel([j*8.05,.019,38+i*2],.12,.038,1.98,ochre)
        }
    })
}
function cargo(x:number,y:number,z:number,a:number,m:number){
    const p=(u:number,v:number,w:number)=>plus([x,y+v,z],plus(mul(radial(a),w),mul(radial(a+tau/4),u)))
    body(p(0,1.35,0),5.9,2.7,2.45,m,a)
    for(const j of [-1,1]){
        for(const y of [.13,2.57])panel(p(0,y,j*1.23),6,.24,.18,graphite,a)
        for(let k=0;k<8;k++)panel(p(-2.8+.8*k,1.35,j*1.21),.19,2.32,.15,m,a)
        panel(p(j*2.94,1.36,0),.14,2.2,2.12,steel,a)
        panel(p(.65,2,j*1.26),1.31,.31,.18,trim,a)
    }
}
landing()
terminal()
controlTower(48,68)
processDeck(-133,-50,94)
derrick(-140,14,-55,169,33,12)
crane(-97,2,-19,-.41,66)
bridge([-31,-4,13],[-93,-4,-36],17,9)
bridge([-49,-3,79],[-142,-3,-11],21,10)
processDeck(-101,126,105)
derrick(-110,15,138,247,42,14)
bridge([-106,-4,118],[-52,-4,94],21,10)
processDeck(139,24,96)
derrick(152,15,44,135,32,11)
crane(110,4,11,-2.74,70)
bridge([48,-3,86],[114,-3,35],19,9)
bridge([34,-6,5],[103,-6,-4],14,7)
for(const j of [-1,1]){
    collector(j*47,102,9,17,355)
    processDeck(j*264,222,128)
    bridge([j*121,-8,100],[j*260,-8,221],24,13)
    derrick(j*270,14,221,j<0?111:202,37,12)
    for(let i=0;i<5;i++){
        const x=j*(52+i*11)
        cyl([x,-37,39+i*8],2.7,75,i%2?steel:ochre)
        beam([x,-68,39+i*8],[x-20*j,-88,29+i*8],2.7,steel)
    }
}
level(1,()=>{
    for(let j=0;j<6;j++){
        const x=-27+j*10.2
        body([x,21,97],8,21,10,steel)
        cyl([x,32,97],3.95,6,trim)
        cyl([x,35,97],3.65,.6,vent)
        if(j%2===0)aerial([x,35.4,97],15)
    }
    for(let i=0;i<3;i++){
        const x=-40-i*1.8,z=64+i*8
        cyl([x,9,z],.88,18,graphite)
        part(dish,[x,20,z],[6.2,6.2,6.2],trim,[.34,.63,-.68])
        beam([x,20,z],[x+2,24,z-4],.14,steel)
        part(ball,[x+2,24,z-4],[.4,.4,.4],amber)
    }
    for(const j of [-1,1])for(let i=0;i<10;i++){
        const x=j*(29+i*3.44)
        cyl([x,3.7,108],1.45,16,steel)
        part(hoop,[x,9,108],[1.45,3,1.45],ochre)
        if(i%3===1)cable([x,12.1,108],[j*47,31,104],3,.082)
    }
})
level(2,()=>{
    for(const j of [-1,1]){
        for(let i=0;i<8;i++)cargo(j*(i*5.8+12),0,54+(i%2)*2,.12*j,i%3?blue:ochre)
        for(let i=0;i<3;i++)cargo(j*(i*6.3+30),2.72,55,0,i===1?oxide:hull)
        rail([j*11,0,51],[j*51,0,51])
        for(let k=0;k<4;k++){
            const x=j*(13+k*10)
            panel([x,1.82,51],.18,3.66,.21,steel)
            panel([x,3.72,51],1.42,.54,.42,graphite)
            panel([x,3.72,50.77],1.22,.33,.12,light)
            lamp([x,3.68,50.12],12,ivory,9.7,.28)
        }
    }
})
// Suspension, service trunks, and secondary processing gear break the
// silhouette between the intakes. No structure crosses the approach gate.
level(1,()=>{
    for(const j of [-1,1]){
        const x=j>0?139:-133,z=j>0?24:-50
        for(let i=0;i<4;i++){
            const a=at(x+(i%2?26:-26),-24,z+(i>1?35:-35))
            const b=at(x+(i%2?32:-32),-72,z)
            beam(a,b,1.3,graphite,true)
            beam(a,plus(b,[0,12,0]),.56,trim)
            cable(a,at(8*j,-49,0),17+i*6,.22)
        }
        for(let i=0;i<7;i++){
            const y=-16-i*4
            const a=at(x,y,z+16)
            beam(a,at(x,y,z-9),.95,i%3?steel:ochre)
            beam(a,at(x+j*29,y,z+16),1.09,chrome)
        }
        for(const k of [-1,1]){
            const v=at(x+k*55,-4.4,z-31)
            part(block,v,[8,9.6,14.8],hull)
            for(let i=0;i<12;i++)panel(plus(v,[0,3.2-i*.53,-7.45]),6.8,.29,.32,graphite)
            panel(plus(v,[0,3.9,-7.68]),7,.145,.24,light)
        }
        for(let i=0;i<4;i++){
            const q=at(j*(22+i*2.42),-48,22+i*1.12)
            cyl(q,1.01,41,i?steel:ochre,pipe)
            beam(plus(q,[0,-20,0]),at(j*9,-86,i*2),1,chrome)
        }
    }
})
const root=process.argv[2]!
const weather=JSON.parse(readFileSync(join(root,'fields.json'),'utf-8'))
const write=(name:string,data:ArrayBufferView)=>writeFileSync(join(root,name+'.bin'),new Uint8Array(data.buffer,data.byteOffset,data.byteLength))
write('vertices',new Float32Array(vertices))
write('indices',new Uint32Array(indices))
let count=0,triangles=0
const pages=levels.map((items,i)=>{
    if(items.length%20)throw Error('Truncated geometry')
    const data=new Float32Array(items)
    const words=new Uint32Array(data.buffer)
    for(let k=0;k<items.length;k+=20){
        for(let j=k+16;j<k+20;j++)words[j]=items[j]!
        triangles+=words[k+19]!/3
    }
    write('parts'+i,data)
    count+=items.length/20
    return {parts:items.length/20,count,triangles}
})
write('lamps',new Float32Array(lamps))
const bolt=channel()
write('channel',bolt)
const scene={version:1,lights:lamps.length/12,segments:bolt.length/8,shot,...weather,meshes,vertices:vertices.length/8,indices:indices.length,pages,count}
writeFileSync(join(root,'scene.json'),JSON.stringify(scene,null,2))
console.log(pages)
