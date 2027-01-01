import {graph,validate,shading,bind} from '../../authoring/sdk.js'
import {handControl,finishHands} from '../../creation/filigree-hands.js'
import {labelAtlas,labelCoverage} from '../authoring/programs.js'
import {handIndex,type HandSide} from '../../creation/styles/hand-finish.js'

for(const bad of [{polish:1.01},{tip:0},{tip:NaN},{softbox:2.01},{side:'wrong' as HandSide}]){
    let accepted=false
    try{finishHands(bad);accepted=true}catch{}
    if(accepted)throw new Error('Invalid plate parameters')
}

export function labels(side:HandSide='both',atlas=false){
    const probe=shading({},()=>({
        surface:bind(atlas?labelAtlas:labelCoverage,{side:handIndex(side)})
    }))
    return validate({...handControl,shading:probe,
        output:{...handControl.output,exr:true,dng:false,preview:false,exposureEV:0},
        nodes:graph(g=>{
            const body=g.skin('watchmaker')
            const stage=g.surface('set',body,g.shadow('window',body))
            g.capture('labels',stage)
            g.display('show',stage)
        })
    })
}
export default labels()
