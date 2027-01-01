import {session} from '../../../authoring/session.js'
import {project,monitor} from './Screens.js'
const graphs=[project(3),project(3,true),project(2),project(1),project(2,false,true),
    monitor(),monitor(true),monitor(false,true)]
export default session(graphs.map((graph,i)=>({name:'sink'+i,graph,trigger:'display'})))
