// Deterministic void-and-cluster ranking. Each channel is a permutation
// of [0,4095] on a torus, with a different seed for each sample dimension.
function rank(seed:number){
    const side=64,n=side**2,initial=410
    const occupied=new Uint8Array(n),energy=new Float64Array(n)
    const random=()=>{seed^=seed<<13;seed^=seed>>>17;seed^=seed<<5;return (seed>>>0)%n}
    const kernel:number[][]=[]
    for(let y=-6;y<=6;y++)for(let x=-6;x<=6;x++)
        kernel.push([x,y,Math.exp(-(x*x+y*y)/(2*1.6*1.6))])
    function toggle(i:number){
        const s=occupied[i]?-1:1
        occupied[i]^=1
        for(const [dx,dy,w] of kernel)
            energy[((i+dx)&63)+64*(((i>>6)+dy)&63)]+=s*w
    }
    function choose(on:number){
        let best=Infinity,id=-1
        for(let i=0;i<n;i++)if(occupied[i]===on){
            const v=on?-energy[i]:energy[i]
            if(v<best){best=v;id=i}
        }
        if(id<0)throw Error('Invalid blue noise state')
        return id
    }
    for(let i=0;i<initial;i++){
        let p=random()
        while(occupied[p])p=random()
        toggle(p)
    }
    for(let i=0;i<n;i++){
        const a=choose(1);toggle(a)
        const b=choose(0);toggle(b)
        if(a===b)break
    }
    const points=occupied.slice(),density=energy.slice(),dst=new Uint32Array(n)
    for(let j=initial-1;j>=0;j--){const i=choose(1);dst[i]=j;toggle(i)}
    occupied.set(points);energy.set(density)
    for(let j=initial;j<n;j++){const i=choose(0);dst[i]=j;toggle(i)}
    return dst
}
export function blueNoise(){
    const a=rank(17),b=rank(17989)
    return a.map((v,i)=>v|(b[i]<<16))
}
