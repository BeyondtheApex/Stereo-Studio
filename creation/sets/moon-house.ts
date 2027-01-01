import {type Vec3,box,paint,sphere,tube,type Paint,type Instance,type Desk} from '../../authoring/sdk.js'

export const blackwood=paint([.092,.046,.049],.39,'wood')
const rose=paint([.226,.071,.034],.405,'wood')
const lacquer=paint([.026,.103,.115],.235,'ceramic')
const amber=paint([2.51,.805,.182],.39,'emissive')
const iron=paint([.07,.081,.111],.37,'metal')
export const bronze=paint([.537,.299,.101],.33,'metal')
const linen=paint([.713,.464,.29],.5)
export const bench:Desk={center:[0,.534],top:.966,half:[.681,.31]}

function ring(out:Instance[],point:(a:number)=>Vec3,r:number,material:Paint,n=48){
    for(let k=0;k<n;k++)
        out.push(tube(point(2*Math.PI*k/n),point(2*Math.PI*(k+1)/n),r,material,6))
}
function post(x:number,z:number,y:number,w:number,h:number,material:Paint,cap=w){
    return tube([x,y,z],[x,y+h,z],[w,cap],material,40)
}

/** Paper globe and bronze work in the moving platform's own coordinates. */
export function lantern(){
    const out:Instance[]=[
        post(0,0,.018,.097,.01,bronze),
        post(0,0,.028,.095,.012,lacquer,.083),
        post(0,0,.04,.081,.008,bronze,.063),
        sphere([0,.142,0],[.101,.121,.101],amber,64),
        post(0,0,.24,.063,.011,bronze,.058),
        post(0,0,.251,.061,.008,lacquer,.052),
        post(0,0,.259,.049,.005,bronze,.038),
        sphere([0,.271,0],.013,bronze,24)
    ]
    for(let j=0;j<10;j++){
        const a=2*Math.PI*j/10
        const point=(k:number):Vec3=>{
            const v=(k/15-.5)*1.95
            const r=.101*Math.cos(v)
            return [r*Math.sin(a),.142+.121*Math.sin(v),r*Math.cos(a)]
        }
        for(let i=0;i<15;i++)out.push(tube(point(i),point(i+1),.0012,bronze,6))
    }
    for(const z of [-.041,.041])out.push(box([0,.018,z],[.468,.001,.0017],bronze))
    for(const sign of [-1,1]){
        out.push(box([sign*.241,.001,0],[.009,.033,.104],bronze))
        for(let i=0;i<9;i++)out.push(box([sign*(.124+i*.013),0,.0526],
            [.004,.007+.014*Math.sin(Math.PI*i/8),.001],bronze))
        out.push(sphere([sign*.24,.005,.047],.005,bronze,12))
    }
    return out
}

/** A night view behind real, layered window joinery. The far screen is
 * emissive so a shot can supply its own landscape in the material callback. */
export function house(){
    const y=bench.top,z=bench.center[1]
    const out:Instance[]=[
        box([0,1.7,-2.54],[16,6,.05],paint([.06,.19,1.3],.8,'emissive')),
        box([0,-.065,0],[12,.12,10],blackwood),
        box([0,.309,-1.56],[10,.628,.139],lacquer),
        box([0,.632,-1.51],[10,.04,.204],rose),
        box([0,.649,-1.425],[10,.012,.021],bronze),
        box([0,y-.028,z],[1.362,.056,.62],rose),
        box([0,y-.062,z],[1.329,.014,.61],bronze),
        box([0,y-.096,z],[1.306,.059,.60],blackwood),
        box([0,.193,z],[1.14,.042,.41],blackwood)
    ]
    for(const sign of [-1,1]){
        for(const d of [-1,1]){
            const x=sign*.572,b=z+d*.242
            out.push(post(x,b,0,.044,y-.12,blackwood,.061),
                     post(x,b,.105,.048,.016,bronze),post(x,b,y-.163,.066,.018,bronze))
        }
        out.push(box([sign*.631,y+.0004,z],[.005,.001,.611],bronze))
        out.push(box([0,y+.0003,z+sign*.27],[1.314,.001,.002],bronze))
    }
    for(let i=-4;i<=4;i++){
        const x=.971*i+.53
        out.push(box([x,1.812,-1.492],[.068,2.365,.083],blackwood),
                 box([x-.028,1.812,-1.439],[.008,2.365,.013],bronze))
        for(const s of [-1,1]){
            for(let j=0;j<3;j++)out.push(box([x+s*(.072+j*.032),1.814,-1.503],[.011,2.36,.025],rose))
        }
        for(const y of [.77,2.31])out.push(box([x+.485,y,-1.445],[.929,.016,.025],blackwood))
    }
    for(const x of [-1.418,.995,1.949]){
        const height=1.641+.213*Math.sin(7*x)
        out.push(post(x,-1.21,height,.007,1.9,iron),
                 sphere([x,height,-1.21],[.103,.172,.103],paint([1.23,.293,.086],.45,'emissive'),40))
        for(const i of [-1,1])out.push(post(x,-1.21,height+i*.141-.013,.065,.024,bronze))
        out.push(post(x,-1.21,height-.281,.011,.137,rose))
    }
    // A slender vase with curling reed stems and blossoms, at the left edge.
    const x=-.557,b=.372
    out.push(post(x,b,y,.046,.084,lacquer,.056),post(x,b,y+.084,.056,.068,lacquer,.021),
             post(x,b,y+.152,.022,.043,lacquer),post(x,b,y+.194,.023,.006,bronze))
    for(let i=0;i<6;i++){
        const a=i*2.49,h=.11+.04*i
        const pt=(u:number):Vec3=>[x-.107*u+.127*u*u*Math.sin(a),y+.192+h*u-.022*u*u,b+.09*u*Math.cos(a)]
        for(let j=0;j<9;j++)out.push(tube(pt(j/9),pt((j+1)/9),.00185,blackwood,6))
        const [tx,ty,tz]=pt(1)
        for(let j=0;j<5;j++)out.push(sphere([tx+.012*Math.sin(1.257*j),ty+.012*Math.cos(1.257*j),tz],
            [.008,.01,.006],linen,12))
        out.push(sphere([tx,ty,tz+.004],.006,bronze,10))
    }
    ring(out,a=>[.19*Math.sin(a),y+.001,.6+.19*Math.cos(a)],.0013,bronze,80)
    return out
}
