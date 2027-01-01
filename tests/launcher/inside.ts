import {runtimeDefaults} from 'studio'
import {runtimeDefaults as local} from '../../authoring/sdk.js'

if(runtimeDefaults!==local)throw new Error('Alias loaded a second SDK')
export {default} from '../runtime/startup.js'
