import {runtime} from '../../authoring/runtime.js'
import {solverColumns,solverTargets,type ControlTarget} from '../../authoring/runtime-solver.js'

// Preserve the independent C++ table trajectory, including float32 rounding.
const f=Math.fround
const clamp=(n:number)=>Math.max(0,Math.min(1,f(n)))
const targets=Array.from({length:240},(_,i):ControlTarget=>{
    const tick=i+1
    const alpha=clamp(tick/50)
    const depth=f(clamp((tick-50)/32)-clamp((tick-160)/35))
    const mix=(a:number,b:number)=>f(f(f(a)*f(1-alpha))+f(f(b)*alpha))
    return {owner:tick,tick,position:[mix(-.4,.16),mix(1.18,f(f(1.24)-f(depth*f(.33)))),mix(.23,.38)]}
})

if(false){
    // @ts-expect-error Two coordinates do not define a world position.
    solverTargets('bad',[{owner:1,tick:1,position:[0,1]}])
    // @ts-expect-error Grip is a held boolean.
    solverTargets('bad',[{owner:1,tick:1,position:[0,1,2],grip:2}])
}
function reject(action:()=>unknown){
    try{action()}catch{return}
    throw Error('Invalid solver input accepted')
}
reject(()=>solverColumns('same','same'))
reject(()=>solverTargets('bad',[]))
reject(()=>solverTargets('bad',[targets[0]!,targets[0]!]))
reject(()=>solverTargets('bad',[{...targets[0]!,tick:0}]))
reject(()=>solverTargets('bad',[{...targets[0]!,position:[1e100,0,0]}]))
reject(()=>solverTargets('bad',[{...targets[0]!,position:[0,NaN,0]}]))

export default runtime({
    fixedHz:120,
    entities:[{space:'control',name:'hand'},...targets.map(t=>({space:'take',name:String(t.tick)}))],
    columns:[...solverColumns('command','observed'),solverTargets('trajectory',targets)],
    modules:['observe'],
    events:['solver.feedback']
})
