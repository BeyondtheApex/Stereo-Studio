import {type V,plus,sub,mul,unit,cross} from './mesh.ts'

// Reference channel in kilometres. Keep junctions on their parent curves
// and taper the radiance of the finer leaders towards their extremities.
export function channel(){
    let state=17
    const random=()=>{
        state=(Math.imul(state,1103515245)+12345)>>>0
        return state/4294967296
    }
    const points:V[]=[]
    const emit=(a:V,b:V,n:number,energy:number,tip:number)=>{
        let src=[a,b]
        const axis=unit(sub(b,a)),u=unit(cross(axis,[0,0,1])),v=cross(axis,u)
        for(let i=0;i<n;i++){
            const dst:V[]=[]
            for(let k=0;k+1<src.length;k++){
                const x=src[k]!,y=src[k+1]!
                const d=Math.hypot(...sub(x,y))
                dst.push(x,plus(plus(x,mul(sub(y,x),.38+.24*random())),
                    plus(mul(u,d*(random()-.5)*.46),mul(v,d*(random()-.5)*.37))))
            }
            dst.push(b);src=dst
        }
        const power=(i:number)=>energy*(1-(1-tip)*(i/(src.length-1))**1.4)
        for(let k=1;k<src.length;k++){
            points.push(src[k-1]!,src[k]!)
            levels.push(power(k-1),power(k))
        }
        return src
    }
    const levels:number[]=[]
    const core=emit([-2.53,9.8,-25.5],[-.74,1.45,-27.2],8,1,.66)
    for(const [i,dir] of [[11,-1],[19,1],[26,1],[32,-1],[41,-1],[48,1]] as const){
        const a=core[4*i]!
        const branch=emit(a,plus(a,[dir*(1.36+.97*random()),-1.37-random(),-.33+random()]),6,.31,.023)
        for(const j of [12,23,38,47]){
            const b=branch[j]!
            emit(b,plus(b,[dir*(.12+.48*random()),-.54*random(),-.21]),4,.089,0)
        }
    }
    return new Float32Array(points.flatMap((v,i)=>[...v,levels[i]!]))
}
