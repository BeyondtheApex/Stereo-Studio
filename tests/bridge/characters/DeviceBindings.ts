import {bindings} from '../../../authoring/bindings.js'
import mixed from './Bindings.js'

// The actor source owns animation. Both project controls come from another
// GPU graph without a logical world, CPU recording or physics instance.
export default bindings({casts:mixed.casts!})
