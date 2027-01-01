import graph from './Published.js'
import {session} from '../../../authoring/session.js'

// The host provides both acceleration ports to each unit. A display pulse
// follows the current version while an exposure keeps its initial version.
export default session([
    {name:'preview',graph,trigger:'display'},
    {name:'exposure',graph,trigger:'progressive',event:'shoot',iterations:3,budgetUs:200}
])
