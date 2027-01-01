import {graph} from '../../../authoring/sdk.js'

export default graph(g=>{
    const skin=g.skin('rig')
    const color=g.surface('color',skin)
    g.display('display',color)
    g.capture('capture',color)
    g.skin('rig')
})
