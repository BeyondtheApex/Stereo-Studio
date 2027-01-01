import {runtime} from '../../authoring/runtime.js'
import {feedback} from '../../authoring/solver.js'
export default runtime({fixedHz:120,entities:[{space:'rig',name:'wrist'}],
    columns:[feedback(4).column([])]})
