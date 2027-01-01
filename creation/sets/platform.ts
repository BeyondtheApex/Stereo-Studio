import {box,mesh,paint,sphere,tube,world,solid,type Instance,type Vec3} from '../../authoring/sdk.js'
import {plant} from './loft.js'

const wood=paint([.34,.122,.053],.4,'wood')
const steel=paint([.029,.061,.073],.41,'metal')
const tile=paint([.32,.27,.218],.58,'ceramic')
const edge=paint([.744,.405,.093],.44)
const rail=paint([.125,.148,.156],.37,'metal')
const frost=paint([.99,.525,.29],.44,'emissive')
function bench(x:number,z:number):Instance[]{
    const out:Instance[]=[]
    for(const s of [-1,1]){
        for(const dx of [-.142,.142]){
            out.push(box([x+dx,.195,z+s*.535],[.042,.39,.035],steel))
        }
        out.push(box([x,.368,z+s*.535],[.404,.047,.043],steel))
    }
    for(let j=0;j<6;j++){
        out.push(box([x+(j-2.5)*.069,.417,z],[.065,.046,1.39],wood))
    }
    for(const s of [-1,1]){
        const p:Vec3=[x-.197,.35,z+s*.535]
        out.push(tube(p,[x-.27,.944,p[2]],.018,steel))
    }
    for(let j=0;j<4;j++)out.push(box([x-.202-j*.014,.61+j*.096,z],[.046,.09,1.38],wood))
    return out
}
function ridge(z:number,y:number,h:number,color:Vec3,phase:number){
    const vs:Vec3[]=[],ids:number[]=[]
    for(let i=0;i<=160;i++){
        const x=(i-80)*.41
        const top=h*(.56*Math.sin(.65*x+phase)+.34*Math.sin(1.3*x+phase*.3)+.14*Math.sin(5.2*x+phase))
        vs.push([x,top,0],[x,-5,0])
        if(i!==0)ids.push(2*i-2,2*i-1,2*i,2*i-1,2*i+1,2*i)
    }
    return mesh([0,y,z],vs,ids,paint(color,.75,'emissive'))
}
export function station({continuousFloor=false}={}){
    const scenery:Instance[]=[
        ...bench(-1.67,.10),
        box([0,-.045,.1],[16,.08,6],paint([.052,.062,.066])),
        box([0,3,-13],[150,40,.2],frost),
        sphere([-1.86,2.29,-10],.69,paint([3.9,2.4,.86],.35,'emissive'),72),
        ridge(-8,1.01,.53,[.477,.278,.211],.34),
        ridge(-7,.74,.45,[.281,.196,.174],1.25),
        ridge(-5.5,.62,.42,[.084,.105,.123],3.44),
        box([0,.01,-1.78],[15,.02,.10],edge),
        box([0,.465,-2.25],[15,.042,.042],rail),
        box([0,.856,-2.25],[15,.058,.05],steel),
        box([0,2.52,-1.966],[15,.105,.16],steel),
        box([0,2.47,-1.87],[15,.013,.028],paint([2.1,1.4,.58],.4,'emissive')),
        ...plant([-3.04,0,-1.53],.91,19)
    ]
    if(continuousFloor)scenery.push(box([0,-.015,0],[23.19,.030,4.193],tile))
    for(let i=-14;i<=14;++i){
        if(!continuousFloor)for(let j=-3;j<=3;j++)scenery.push(box([i*.8,-.015,j*.60],[.790,.030,.593],tile))
        scenery.push(box([i*.8,.45,-2.25],[.027,.90,.032],steel))
    }
    for(let i=-5;i<=5;i++){
        scenery.push(box([i*2.25+.15,1.30,-1.95],[.124,2.6,.12],rail))
        scenery.push(tube([i*2.25+.15,1.88,-1.95],[i*2.25+.72,2.52,-1.95],.031,steel))
    }
    return world({
        objects:{benchSeat:solid({...box([-1.67,.417,.10],[.41,.046,1.39],wood),visible:false})},
        scenery,
        lights:{
            focus:[-1.22,.95,-.24],halfWidth:2.55,
            points:[
                {at:[-.22,1.9,.95],rgb:[1,.766,.516],radius:.64,power:.57},
                {at:[-1.94,1.4,-1.51],rgb:[1,.313,.076],radius:.34,power:.19}
            ]
        }
    })
}
