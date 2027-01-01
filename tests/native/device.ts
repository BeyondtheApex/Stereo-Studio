import project from './ports.js'
import type {Project} from 'studio/launcher'

// Same program, settings, and packet format. Only the producers change.
export default {...project,modules:['device.dll']} satisfies Project
