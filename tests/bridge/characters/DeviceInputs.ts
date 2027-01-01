import {Renderer} from '../../../authoring/renderer.js'
import {session} from '../../../authoring/session.js'
import {float,type V4} from '../../../authoring/standard/records.js'
import {deviceInputs} from 'studio/shaders'
import mixed from './Mixed.js'

const keys:readonly {hand:V4,accent:V4}[]=[
    {hand:[0,0,0,1],accent:[0,0,1,1]},
    {hand:[-.8,2.36,.46,1],accent:[.4,.2,1,1]}
]
export function drive(phase:number){
    const target=mixed.pipelines[0]!.graph
    const bytes=(name:string)=>target.resources.find(r=>r.name===name&&r.external)!.width
    const g=new Renderer()
    const words=keys.flatMap(k=>[...k.hand,...k.accent]).map(float)
    const controls=g.buffer('keys',words.length*4,words)
    const transforms=g.buffer('transforms',bytes('poses'))
    const colors=g.buffer('colors',bytes('tint'))
    g.elements('publish',g.bind(deviceInputs,{keys:controls,transforms,colors},{phase,selected:2}),1)
    return session([
        {name:'device',trigger:'display',slots:2,
            graph:g.plan({colors:{view:colors},transforms:{view:transforms}})},
        {name:'actors',trigger:'display',slots:2,graph:target,links:[
            {input:'tint',producer:'device',output:'colors',selection:'current'},
            {input:'poses',producer:'device',output:'transforms',selection:'current'}
        ]}
    ])
}

export default drive(.5)
