// Package the scene from the public SDK. A single indexed source fans out
// to two encoders and a second, independent source samples the other lens.
import type {Project} from 'studio/launcher'
import {asset,graph,launch,rotary,scene,schedule} from 'studio'
import {lenses} from './lenses.js'

const mode=asset('mode',s=>s.trim())
const frozen=mode==='frozen'
const integrate=mode==='integrate'
const outputs=lenses(frozen?'frozen':'instant')
const program=scene({
    outputs,
    nodes:graph(g=>{
        const skin=g.skin('skin')
        const lit=g.surface('geometry',skin,g.shadow('shadow',skin))
        g.capture('raw',lit)
        g.display('monitor',g.grade('grade',lit))
    }),
    timeline:[{t:0,position:[-.4,1.18,.23],grip:false}],duration:1,on:[],
    output:{exr:true,dng:false,preview:false,exposureEV:0,bits:12,blackLevel:64,
            cfa:'RGGB',gain:[1,1,1],readNoise:0},
    history:0,customStrength:0,
    ...(integrate?{sequence:schedule({shutter:rotary(90,180,3,'triangle')})}:{})
})
export default {
    program,
    launch:launch({
        device:{headless:true,validate:true},
        clock:{displayHz:90,physicsHz:120},
        scene:{size:{width:320,height:180},shadow:256},
        playback:{frames:13},diagnostics:{metrics:'frames.csv',profile:true},
        events:{sources:[{name:'meter',frequencyHz:mode.startsWith('fast')?180:mode==='split'?24:15},
                         {name:'flash',frames:[1,6,11]}]},
        capture:{folder:'shots',exact:integrate||mode==='split'||mode==='fast-exact'}
    })
} satisfies Project
