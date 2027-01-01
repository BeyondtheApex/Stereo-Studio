import {withRuntime} from '../../../authoring/sdk.js'
import program from './Writers.js'

export default withRuntime(program,{base:{simulation:'realtime'}})
