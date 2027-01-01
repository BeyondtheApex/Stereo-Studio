// One deterministic source for fixed steps, missed displays and exact exposures.
import studio from '../../authoring/studio.js'
import {withRuntime} from '../../authoring/sdk.js'

const rest:[number,number,number]=[-.40,1.18,.23]
export default withRuntime({...studio,duration:10,
    sequence:{
        ownership:[{at:0,until:10,owner:'replay'}],
        replay:[{at:0,position:rest,grip:false},{at:.091,position:rest,grip:true},
                {at:.098,position:rest,grip:false}],
        markers:[{at:.091,name:'press'},{at:.098,name:'release'},
                 {at:9.998,name:'trailing'},{at:10,name:'end'}],
        photoHz:24,shutter:{openSeconds:0,closeSeconds:.016,samples:8}
    }
},{base:{simulation:'fixed',clock:{physicsHz:120,displayHz:90,startSeconds:0,endSeconds:10}}})
