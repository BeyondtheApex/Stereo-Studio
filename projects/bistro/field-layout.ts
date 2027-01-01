// Two static probe grids, dense around the interior walls and coarse outside.
// The same records bound the GPU bake and the runtime lookup.
const zones=[
    {origin:[-14.25,.49,.25],step:.50,size:[36,11,40]},
    {origin:[-39.25,.53,-18.75],step:1.50,size:[48,17,48]}
]
export function volumeLayout(){
    const data:number[]=[]
    let count=0
    for(const {origin,step,size} of zones){
        data.push(...origin,step,...size,count)
        count+=size.reduce((a,b)=>a*b,1)
    }
    if(count>65535)throw Error('Probe bake needs a second dispatch dimension')
    return {volumes:new Float32Array(data),count}
}
