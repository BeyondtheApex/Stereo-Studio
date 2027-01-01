// Valid TypeScript, invalid computed physical value. Keep prior IR on failure.
import source from '../../authoring/studio.js'
import {keyframes} from '../../authoring/sdk.js'
export default {...source,tracks:keyframes('camera.fov',[{t:0,value:125+1}]).tracks}
