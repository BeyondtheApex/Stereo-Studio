import project from './device.js'
import type {Project} from 'studio/launcher'

export default {...project,modules:['device.dll','bias.dll','relay.dll']} satisfies Project
