import {runtime} from '../../../authoring/runtime.js'
import {columns,count} from './MotionRows.js'

export default runtime({fixedHz:120,columns,
    entities:Array.from({length:count},(_,i)=>({space:'skeleton',name:'row'+i}))})
