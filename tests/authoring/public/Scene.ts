// All authoring is through the same name available to external studio projects.
import {scene,world,box,paint,graph,shading,pointSpread,dolly,schedule,type LensTap} from 'studio'

const weights:LensTap[]=[[0,0,4],[-1,0,1],[1,0,1]]
const glass=shading({},()=>({filters:{spread:pointSpread(weights)}}))
const path=dolly([
    {t:0,at:[0,1.12,0],distance:1.32,fov:39,yaw:.2,pitch:.08},
    {t:1,at:[0,1.12,0],distance:1.22,fov:40,yaw:.4,pitch:.08}
])
const layout=world({objects:{card:box([0,1.09,.12],[.18,.11,.08],paint([.32,.45,.1]))}})
if(false){
    // @ts-expect-error a tap needs two offsets and one weight
    pointSpread([[0,1]])
    // @ts-expect-error a camera path must contain at least one pose
    dolly([])
    // @ts-expect-error a view always specifies a field of view
    dolly([{t:0,at:[0,0,0],distance:1,yaw:0,pitch:0}])
}
export default scene({
    world:layout,motion:path,sequence:schedule({}),shading:glass,
    nodes:graph(g=>{
        const skin=g.skin('source')
        const light=g.surface('surface',skin,g.shadow('sun',skin))
        g.display('monitor',g.grade('grade',light))
        g.capture('plate',g.filter('sensor',glass.filters.spread,light))
    }),
    timeline:[{t:0,position:[-.4,1.18,.23],grip:false}],duration:1,on:[],
    output:{exr:true,dng:false,preview:true,exposureEV:0,bits:12,blackLevel:64,
        cfa:'RGGB',gain:[1,1,1],readNoise:0},
    history:0,customStrength:0
})
