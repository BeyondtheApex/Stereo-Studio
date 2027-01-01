import {type Vec3,paint,box,sphere,tube,mesh,world,type Instance,type SceneLights as LightRig,
        type Desk,type Paint,type Vec2} from '../../authoring/sdk.js'

const oak=paint([.395,.218,.128],.405,'wood')
const walnut=paint([.173,.074,.034],.46,'wood')
const brass=paint([.67,.425,.169],.29,'metal')
const iron=paint([.028,.036,.043],.51)
const ivory=paint([.735,.681,.575],.52,'ceramic')
const teal=paint([.055,.124,.142],.73,'ceramic')
const seam=paint([.031,.064,.072],.83)
const glaze=paint([.028,.146,.17],.26,'ceramic')
export const day:LightRig={
    focus:[0,1.06,.24],halfWidth:2.3,
    points:[
        {at:[.81,1.542,-1.46],rgb:[1,.48,.16],radius:.20,power:.065},
        {at:[-.67,1.69,1.02],rgb:[1,.918,.847],radius:.65,power:.104}
    ]
}
export const top:Desk={center:[0,.545],half:[.68,.32],top:.99}
function disk(base:Vec3,r:number,h:number,m:Paint,taper=1){
    return tube(base,[base[0],base[1]+h,base[2]],[r,taper*r],m,48)
}
export function plant(center:Vec3,scale=1,leaves=22):Instance[]{
    const ware=paint([.32,.26,.192],.5,'ceramic')
    const [x,y,z]=center
    const out:Instance[]=[
        disk(center,.12*scale,.265*scale,ware,1.3),
        disk([x,y+.26*scale,z],.159*scale,.016*scale,ware),
        disk([x,y+.275*scale,z],.147*scale,.003*scale,paint([.033,.021,.014],.86))
    ]
    for(let i=0;i<leaves;i++){
        const a=i*2.39996,dx=Math.cos(a),dz=Math.sin(a)
        const reach=.36+.21*Math.cos(.715*i),height=.6+.37*Math.sin(-.53*i)
        const vs:Vec3[]=[],faces:number[]=[]
        for(let j=0;j<=10;j++){
            const f=j/10
            const width=.0001+.076*Math.pow(Math.sin(Math.PI*f),.74)
            const d=.062+reach*f
            const h=.28+height*(1-Math.pow(1-f,2))-.14*f*f*f
            for(const s of [-1,0,1]){
                vs.push([scale*(dx*d+dz*width*s),scale*(h-Math.abs(s)*width*.48),scale*(dz*d-dx*width*s)])
            }
            if(j<10)for(let s=0;s<2;s++){
                const k=j*3+s
                faces.push(k,k+3,k+1,k+1,k+3,k+4)
            }
        }
        out.push(mesh(center,vs,faces,paint([.023,.102+.03*Math.cos(a),.047],.42,'leaf')))
    }
    return out
}
export function interior():Instance[]{
    const parts:Instance[]=[
        box([0,-.05,0],[14,.10,15],paint([.196,.151,.129],.57,'wood')),
        box([0,2,-2],[9,5,.10],teal),
        box([0,3.50,-1.86],[8,.12,.40],ivory),
        box([2.45,1.75,0],[.14,3.6,9],teal),
        box([-2.48,1.75,0],[.14,3.6,9],paint([.42,.49,.48],.63,'ceramic')),
        box([-1.87,1.62,-1.915],[2.12,3.28,.045],paint([1.48,1.83,2.15],.7,'emissive')),
        box([1.87,1.75,-1.905],[1.62,3.6,.085],iron),
        box([1.013,1.75,-1.838],[.009,3.6,.015],paint([3.5,1.8,.62],.45,'emissive')),
        box([1.26,.438,-1.42],[1.65,.84,.50],walnut),
        box([1.26,.87,-1.42],[1.695,.038,.55],ivory),
        ...plant([-1.18,.015,-.92],1.42),...plant([1.50,.892,-1.41],.63),
        disk([.81,.89,-1.46],.168,.025,iron),
        disk([.81,.915,-1.46],.021,.465,brass),
        disk([.81,1.345,-1.46],.078,.045,brass),
        sphere([.81,1.542,-1.46],.18,paint([3.25,1.54,.51],.3,'emissive'),48)
    ]
    for(let i=-4;i<=4;i++)parts.push(box([.69*i,1.8,-1.948],[.007,3.6,.006],seam))
    for(let i=0;i<6;i++)parts.push(box([-.81-.435*i,1.66,-1.86],[.026,3.4,.055],iron))
    for(const y of [.42,2.32,2.94])parts.push(box([-1.70,y,-1.86],[1.87,.033,.053],iron))
    for(let i=0;i<25;i++)parts.push(box([1.072+i*.059,1.75,-1.831],[.042,3.6,.081],walnut))
    for(let i=0;i<4;i++)parts.push(box([.46+.404*i,.44,-1.164],[.011,.82,.008],iron))
    return parts
}
export function desk({center:[x,z],half:[w,d],top:y}:Desk):Instance[]{
    const parts=[
        box([x,y-.026,z],[2*w,.052,2*d],oak),
        box([x,y-.055,z],[2*w-.012,.009,2*d-.012],brass),
        box([x,y-.07,z],[2*w-.03,.024,2*d-.03],walnut)
    ] as Instance[]
    for(const u of [-1,1])for(const t of [-1,1]){
        const a=x+u*(w-.073),b=z+t*(d-.07)
        parts.push(tube([a,y-.075,b],[a,0,b],[.036,.024],iron))
    }
    return parts
}
export function cup([x,z]:Vec2,y:number):Instance[]{
    const bottom=y+.020,rim=y+.16
    const parts:Instance[]=[
        disk([x,y,z],.105,.006,walnut),
        disk([x,y+.006,z],.072,.016,glaze,1.12),
        tube([x,bottom,z],[x,rim,z],[.08,.081],glaze,64,false),
        tube([x,bottom+.002,z],[x,rim+.0001,z],.075,ivory,64,false),
        tube([x,rim,z],[x,rim+.0001,z],[.081,.075],brass,64,false),
        {...disk([x,bottom+.002,z],.075,.045,paint([.047,.022,.016],.16)),when:'dry'}
    ]
    const ring=(f:number):Vec3=>[x+.077+.046*Math.cos((f-.5)*3.16),y+.091+.046*Math.sin((f-.5)*3.16),z]
    for(let i=0;i<32;i++)parts.push(tube(ring(i/32),ring((i+1)/32),.008,glaze,12,false))
    return parts
}
export function cushion([x,z]:Vec2,y:number):Instance[]{
    const leather=paint([.072,.115,.128],.38,'ceramic')
    const parts:Instance[]=[box([x,y+.004,z],[.256,.008,.216],leather)]
    for(const sign of [-1,1])parts.push(
        box([x+sign*.124,y+.0365,z],[.008,.057,.216],leather),
        box([x,y+.0365,z+sign*.104],[.24,.057,.008],leather))
    return parts.map(p=>({...p,when:'pad'}))
}
export function loft(options:{table?:Desk;cup?:Vec2;pad?:Vec2;fluid?:boolean;soft?:boolean}={}){
    const t=options.table??top
    const fluid=options.cup??[.469,.485],pad=options.pad??[.210,.360]
    return world({
        lights:day,
        physics:{
            table:t,hand:{at:[-.40,t.top+.19,.23],radius:.04},
            prop:{at:[-.27,t.top+.065,.32],radius:.065,color:[.10,.35,.43],finish:'inlaid'},
            fluid:{center:fluid,enabled:options.fluid??false},pad:{center:pad,enabled:options.soft??false}
        },
        objects:{},
        scenery:[...interior(),...desk(t),...cup(fluid,t.top),...cushion(pad,t.top)]
    })
}
