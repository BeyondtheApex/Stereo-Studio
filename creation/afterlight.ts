import {posterSurface,posterFinish} from './styles/programs.js'
import {scene,shading,bind,schedule,animate} from '../authoring/sdk.js'
import {rig} from '../authoring/rig.js'
import {blink,expression,face,glance,smile} from '../authoring/motionlib/expressions.js'
import {film,score} from './late-train.js'
import {station} from './sets/platform.js'

const sitting=score.sections[5]!.start,turn=score.sections[6]!.start
const depart=score.sections[8]!.start

// Poster inks warm up as the train light crosses the platform. All geometry
// and cloud shapes are anchored to world space and shared by the two eyes.
export const print=shading({
    horizon:[1.63,.687,.32],zenith:[.094,.184,.353],blue:[.017,.038,.11],
    grain:.024,edge:.57,tiles:[.8,.6],
    amber:animate([.97,.517,.181],{t:turn-.92,value:[.97,.517,.181]},
        {t:turn-.45,value:[1.42,.864,.445]},{t:turn+.95,value:[1.11,.576,.244]}),
    sweep:animate(-4,{t:turn-1.3,value:-4,ease:'linear'},{t:turn+.28,value:2.2}),
    paper:animate(.66,{t:sitting,value:.54},{t:depart,value:.73})
},u=>({
    surface:bind(posterSurface,{horizon:u.horizon,zenith:u.zenith,blue:u.blue,tiles:u.tiles,amber:u.amber,sweep:u.sweep}),
    finish:bind(posterFinish,{blue:u.blue,paper:u.paper,edge:u.edge,grain:u.grain})
}))
export default scene({
    ...film,world:station({continuousFloor:true}),shading:print,history:.08,customStrength:.87,samples:4,
    sequence:schedule({
        markers:[{at:sitting,name:'seat'},{at:turn-.45,name:'signal'},{at:depart,name:'leave'}]
    }),
    skeleton:{...score.skeleton,expressions:face(rig,[
        ...blink(.42,.144),glance(1.04,.23,-.26),...blink(2.38,.178),
        glance(2.71,-.36,-.56),expression(3.6,{browPinch:.34},.32,.55,.42),
        ...blink(sitting-.11,.242),glance(sitting+.23,-.12,-.46,.38),
        expression(sitting+.31,{jawOpen:.112},.25,.32,.50),
        ...blink(turn-1.24,.2),glance(turn-.93,.57,.08,.74),
        expression(turn-.81,{browRaiseLeft:.57,browRaiseRight:.41},.17,.27,.54),
        smile(turn-.46,.54,.93),...blink(turn+.57),glance(depart,.16,.02,.35),...blink(depart+.96,.14)
    ])}
})
