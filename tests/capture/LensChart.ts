import {graph,validate,lensFilters,throughLens,type Objective,raster,shading} from '../../authoring/sdk.js'
import studio from '../../authoring/studio.js'
import {chart} from '../authoring/programs.js'

const profile:Objective={focalLengthMm:60,fNumber:5.6,maxRadius:0,scatter:0}
for(const option of [{fNumber:0},{focalLengthMm:NaN},{scatter:.8},{maxRadius:-.5},
        {scatterWidth:0},{scatterWidth:Infinity},{diffraction:0 as unknown as boolean}]){
    let rejected=false
    try{lensFilters({...profile,...option})}catch{rejected=true}
    if(!rejected)throw new Error('Invalid objective accepted')
}

const model=shading({},()=>({filters:{
    ...lensFilters(profile),
    chart:raster(chart,{})
}}))
export default validate({...studio,shading:model,
    output:{...studio.output,dng:false,preview:false},
    nodes:graph(g=>{
        const body=g.skin('actor')
        const stage=g.surface('stage',body,g.shadow('key',body))
        const chart=g.filter('nyquist',model.filters.chart,stage)
        g.capture('test',throughLens(g,chart,model.filters))
        g.display('display',stage)
    })
})
