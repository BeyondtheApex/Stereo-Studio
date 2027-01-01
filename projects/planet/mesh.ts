// Reusable indexed primitives. Position and normal are float4 aligned.
// Column scale contains metres. Unit cylinders have radius 1 and height 1.
export type V=[number,number,number]
export const plus=(a:V,b:V):V=>[a[0]+b[0],a[1]+b[1],a[2]+b[2]]
export const sub=(a:V,b:V):V=>[a[0]-b[0],a[1]-b[1],a[2]-b[2]]
export const mul=(p:V,s:number):V=>[s*p[0],s*p[1],s*p[2]]
export const unit=(a:V)=>mul(a,1/Math.hypot(...a))
export const cross=(a:V,b:V):V=>[a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]]
export const up:V=[0,1,0]
export const tau=2*Math.PI
export const radial=(angle:number):V=>[Math.sin(angle),0,Math.cos(angle)]
export const vertices:number[]=[],indices:number[]=[]
export const meshes:{vertex:number,first:number,count:number,vertices:number}[]=[]
function mesh(build:(point:(p:V,n:V)=>number,quad:(a:number,b:number,c:number,d:number)=>void)=>void){
    const vertex=vertices.length/8,first=indices.length
    build((p,n)=>{vertices.push(...p,0,...n,0);return vertices.length/8-vertex-1},
          (a,b,c,d)=>indices.push(a,b,c,a,c,d))
    const id=meshes.length
    meshes.push({vertex,first,count:indices.length-first,vertices:vertices.length/8-vertex})
    return id
}
function cube(bevel:number){
    return mesh((v,q)=>{
        for(const n of [[1,0,0],[0,1,0],[0,0,1],[-1,0,0],[0,-1,0],[0,0,-1]] as V[]){
            const a:V=n[0]?[0,1,0]:[1,0,0],b=cross(n,a)
            const bound=.5-bevel
            const values=bevel?[-.5,-bound,bound,.5]:[-.5,.5]
            const edge=values.length
            values.forEach((y,j)=>values.forEach((x,i)=>{
                let p=plus(mul(n,.5),plus(mul(a,x),mul(b,y)))
                const h=p.map(u=>Math.min(bound,Math.max(-bound,u))) as V
                const normal=bevel?unit(sub(p,h)):n
                if(bevel)p=plus(h,mul(normal,bevel))
                const index=v(p,normal)
                if(i&&j)q(index-edge-1,index-edge,index,index-1)
            }))
        }
    })
}
function lathe(n:number,profile:number[][]){
    return mesh((vertex,quad)=>{
        for(let j=0;j<profile.length;j++){
            const [r,y,nr,ny]=profile[j]!
            for(let i=0;i<n;i++){
                const d=radial(tau*i/n)
                const a=vertex(plus(mul(d,r!),mul(up,y!)),plus(mul(d,nr!),mul(up,ny!)))
                const b=a+(i===n-1?1-n:1)
                if(j)quad(a-n,b-n,b,a)
            }
        }
    })
}
function drum(n:number,bevel:number){
    const b=bevel
    return lathe(n,[[0,-.5,0,-1],[1-b,-.5,0,-1],[1,-.5+b,1,0],
        [1,.5-b,1,0],[1-b,.5,0,1],[0,.5,0,1]])
}
export const box=cube(0),block=cube(.035),pipe=drum(12,0),tank=drum(36,.026),pad=drum(16,0)
export const ball=lathe(24,Array.from({length:17},(_,i)=>{
    const a=i*Math.PI/16-Math.PI/2
    return [Math.cos(a),Math.sin(a),Math.cos(a),Math.sin(a)]
}))
export const dish=lathe(32,[[0,-.225,0,-1],[.48,-.175,.28,-.96],[.98,.195,.67,-.742],
    [1,.225,1,0],[.98,.235,-.67,.742],[.48,-.115,-.28,.96],[0,-.165,0,1]])
export const hoop=lathe(48,Array.from({length:9},(_,i)=>{
    const a=tau*i/8
    return [1+.032*Math.cos(a),.032*Math.sin(a),Math.cos(a),Math.sin(a)]
}))
export const segments:number[][]=[
// Seven strokes used for embossed unit identifiers on the architecture.
    [0,1,2,3,4,5],[1,2],[0,1,6,4,3],[0,1,6,2,3],[5,6,1,2],[0,5,6,2,3],
    [0,5,4,3,2,6],[0,1,2],[0,1,2,3,4,5,6],[0,5,6,1,2,3]
]
