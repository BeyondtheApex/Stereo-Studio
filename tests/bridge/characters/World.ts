import {runtime} from '../../../authoring/runtime.js'
import {tint} from './Controls.js'
export default runtime({fixedHz:120,entities:['left','center','right'].map(name=>({space:'cast',name})),
    columns:[tint.column([])]})
