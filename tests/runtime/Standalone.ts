import {runtime} from '../../authoring/runtime.js'
// @ts-expect-error Device settings belong to the host.
if(false)runtime({fixedHz:120,renderTarget:'screen'})
// @ts-expect-error Applications must explicitly choose a fixed clock.
if(false)runtime({modules:['relay']})

export default runtime({
    fixedHz:120, entities:[{space:'app',name:'meter'}],
    modules:['relay','sum','events'],
    events:['meters.changed','local.fire','local.a','local.merged','local.b']
})
