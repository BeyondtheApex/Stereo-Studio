// This entry intentionally must not compile. Only the pre-style linear surface
// can feed a capture node, not the display stream.
import {graph} from '../../authoring/sdk.js'
export default graph(g=>{
    const skin=g.skin('skin')
    const surface=g.surface('surface',skin)
    const film=g.film('film',surface)
    g.display('display',film)
    g.capture('wrong',film)
})
