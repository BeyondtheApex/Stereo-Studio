// A static light grid also covers secondary rays outside the camera frustum.
// Cell/sphere tests are conservative. Reject individual lights at the hit.
export function lightGrid(lamps:number[],step=1.25){
    const n=lamps.length/8
    if(!Number.isInteger(n)||n<=0||n>128||!(step>0))throw Error('Expected 1..128 point lights')
    const lo=[Infinity,Infinity,Infinity],hi=lo.map(x=>-x)
    for(let i=0;i<lamps.length;i+=8){
        const r=lamps[i+3]
        if(!(r>0&&Number.isFinite(r)))throw Error('Invalid light radius')
        for(let j=0;j<3;j++){
            lo[j]=Math.min(lo[j],Math.floor((lamps[i+j]-r)/step))
            hi[j]=Math.max(hi[j],Math.ceil((lamps[i+j]+r)/step))
        }
    }
    const dims=lo.map((x,i)=>hi[i]-x+1)
    const [w,h,d]=dims
    if(!Number.isSafeInteger(w*h*d)||w*h*d>8000000)throw Error('Light grid too large')
    const grid=new Uint32Array((w*h*d+2)*4)
    new Float32Array(grid.buffer).set([...lo,1/step])
    grid.set([...dims,n],4)
    for(let i=0;i<n;i++){
        const p=lamps.slice(8*i,8*i+3).map((v,k)=>v/step-lo[k])
        const r=lamps[8*i+3]/step
        const a=p.map(x=>Math.max(0,Math.floor(x-r)))
        const b=p.map((x,k)=>Math.min(dims[k]-1,Math.floor(x+r)))
        for(let z=a[2];z<=b[2];z++)for(let y=a[1];y<=b[1];y++)for(let x=a[0];x<=b[0];x++){
            const delta=[x,y,z].map((v,k)=>Math.max(Math.abs(p[k]-v-.5)-.5,0))
            if(delta[0]**2+delta[1]**2+delta[2]**2>(r+.0001)**2)continue
            const cell=(2+x+w*(y+h*z))*4
            grid[cell+(i>>5)]|=1<<(i&31)

        }
    }
    return grid
}
