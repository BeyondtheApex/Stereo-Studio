// View IDs are the history keys. The multiview mask uses the order of this
// array, never an assumed left/right image index.
export const mono=[{id:'main',offset:0}]
export const stereo=[{id:'left',offset:-.032},{id:'right',offset:.032}]
// Used by bake.py when neither --vr nor --mono is specified.
export const simulatedVR=false
export const views=(enabled:boolean=simulatedVR)=>enabled?stereo:mono
export const lens={near:.05,far:180,fov:58*Math.PI/180,fps:60,sharpness:.12}
export const flags={cull:1,normal:2,ibl:4,sunShadow:8,local:16,gi:32,reflection:64,
    denoise:128,glass:256,temporal:512,bloom:1024,soft:2048,localShadow:4096,decal:8192,mask:16384,hitLights:32768,grid:65536,practicals:131072,film:262144,adaptive:524288,dielectric:1048576,reuse:2097152,field:4194304,weighted:8388608}
export const full=Object.values(flags).reduce((a,b)=>a|b,0)
// Shared by the offline IBL integrator, the reference renderer and every shot.
const axis=[-.56,.79,.245]
export const sun=[...axis.map(v=>v/Math.hypot(...axis)),7.15]
// The imported chandelier has one light at its combined bounding-box
// centre. These optional low-power warm emitters sit inside the four bulbs.
// Their world positions come from the islands of Paris_Lantern_01.
export const practicals=[
    [-4.35,2.66,7.86],[-3.75,2.65,9.25],[-2.18,2.66,10.14],[-.60,2.65,11.01]
].map((p,i)=>({p,type:'point',name:'counter_'+i,color:[1,.73,.40],intensity:17.5,range:3.25}))
export const cameras:Record<string,number[][]>={
    street:[[-25.7,2.62,10.95],[-10.2,2.9,12.8]],
    terrace:[[-17.35,2.03,10.75],[-9.3,2.38,9.2]],
    counter:[[-6.66,1.96,9.47],[-2.54,1.85,8.85]],
    window:[[-4.7,2.03,6.65],[-10.1,1.75,9.25]],
    shelf:[[-4.37,1.985,10.83],[-2.05,1.94,8.15]],
    corner:[[-12,2.15,21.7],[-9,2.4,10]],
    tables:[[-9.45,1.81,11.23],[-3.7,1.87,13.7]]
}
// Uniform-time knots. Interpolate yaw and pitch independently of position
// so the camera can pan around the room without cutting across a table.
//                 X      Y      Z    yaw pitch (degrees, +X to +Z)
const route=[
    [-25.70,2.62,10.95,   7,  1],
    [-23.17,2.47,10.78,   5,  2],
    [-20.56,2.19,10.80,   0,  4],
    [-18.01,2.04,10.90,  -9,  4],
    [-15.83,2.00,11.25, -12,  2],
    [-13.95,2.04,11.79, -13, -2],
    [-12.16,2.07,11.47, -11, -2],
    [-10.45,2.10,10.81,  -3, -1],
    [ -8.94,2.07, 9.88,  -2,  0],
    [ -7.30,1.98, 9.52,  -6, -1],
    [ -5.83,1.98, 9.60, -16, -2],
    [ -4.62,2.02,10.58, -39, -2],
    [ -3.86,2.01,11.26, -65, -4]
]
export function pose(name:string,t:number){
    if(Object.hasOwn(cameras,name))return cameras[name]!
    if(name!=='route')throw Error('No camera '+name)
    const x=Math.min(1,Math.max(0,t))*(route.length-1)
    const i=Math.min(route.length-2,Math.floor(x)),u=x-i
    const [px,py,pz,yaw,pitch]=route[i]!.map((a,k)=>{
        const b=route[i+1]![k]!
        const ma=i?(b-route[i-1]![k]!)*.5:0
        const mb=i+2<route.length?(route[i+2]![k]!-a)*.5:0
        return a+(b-a)*u*u*(3-2*u)+ma*u*(u-1)**2+mb*u*u*(u-1)
    })
    const angle=yaw!*Math.PI/180
    return [[px!,py!,pz!],[px!+Math.cos(angle),py!+Math.tan(pitch!*Math.PI/180),pz!+Math.sin(angle)]]
}
