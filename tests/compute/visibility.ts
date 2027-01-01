// Native stable compaction with CPU-generated boxes for exact membership.
import {asset,buffer,compute,computePlan,readback,visibility} from '../../authoring/sdk.js'

type Vec4 = readonly [number,number,number,number]
type Trial = {spheres:Vec4[];centers:number[];capacity:number;radius?:number;zeroPlane?:boolean}
const cases=asset('cases',text=>JSON.parse(text) as Trial[])
const runs=cases.map(({spheres:data,centers,capacity,radius,zeroPlane},i)=>{
    const id='case'+i
    const spheres=buffer(id+'Data',{element:'float4',capacity:Math.max(data.length,1),length:data.length,
        initial:data.length?data:[[0,0,0,-1]],life:'static'})
    const planes=buffer(id+'Frusta',{element:'float4',capacity:centers.length*6,life:'static',
        initial:centers.flatMap((x):Vec4[]=>[
            [zeroPlane?0:1,0,0,1-x],[-1,0,0,1+x],[0,1,0,1],[0,-1,0,1],[0,0,1,0],[0,0,-1,1]])})
    const pass=visibility(id,{spheres,planes,capacity,vertices:6,firstVertex:2,radius})
    return {buffers:[spheres,planes,...pass.buffers],step:pass.step,readbacks:[
        readback(id+'List',pass.visible),readback(id+'Command',pass.command),readback(id+'Status',pass.status),
        readback(id+'Mask',pass.masks),
    ]}
})
export default compute(computePlan({buffers:runs.flatMap(r=>r.buffers),steps:runs.map(r=>r.step),
    readbacks:runs.flatMap(r=>r.readbacks)}))
