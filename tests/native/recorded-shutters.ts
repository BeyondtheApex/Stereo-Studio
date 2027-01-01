// Keep the original GPU input and world. Change only the output graph.
import base from './records.js'
import {lenses} from '../launcher/lenses.js'
import type {StudioIR} from '../../authoring/sdk.js'

export default {...base,outputs:lenses('controls'),
    output:{...base.output,exr:true,dng:false,preview:false}} satisfies StudioIR
