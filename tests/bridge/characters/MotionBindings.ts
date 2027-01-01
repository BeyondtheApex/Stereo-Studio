import {bindings} from '../../../authoring/bindings.js'
import {controls} from './MotionRows.js'
import mixed from './Bindings.js'

const columns=controls.map(({layout,name,stride})=>({unit:'actors',column:name,port:'cast.'+name,layout,stride}))
const runtime={program:'MotionWorld.ir.json',columns}
for(const bad of [{layout:'unrelated'},{stride:16},{countPort:'length'}]){
    try{
        bindings({casts:mixed.casts,runtime:{...runtime,columns:[{...columns[0]!,...bad}]}})
    }catch(e){
        if(String(e).includes('Incompatible character provider'))continue
        throw e
    }
    throw Error('Accepted incompatible motion column')
}
export default bindings({casts:mixed.casts,runtime})
