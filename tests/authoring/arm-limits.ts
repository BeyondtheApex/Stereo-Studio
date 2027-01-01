import {keyframes,overrideTracks,validate} from '../../authoring/sdk.js'
import {palmOrientation} from '../../authoring/motionlib/palms.js'
import shot from '../../creation/orrery.js'

// Deliberately unsafe blocking. The hand intersects the table when raised.
// The later roll and attention fade crossed opposite branches at frames
// 169 and 173 on a 30 Hz grid. Keep independent of subsequent fixes to the take.
const motion=overrideTracks({duration:shot.duration,tracks:shot.tracks??[]},
    keyframes('actor.leftWeight',[{t:0,value:0},{t:1.91,value:0},{t:2.93,value:1},{t:6.35,value:1}]),
    keyframes('actor.leftHand',[
        {t:0,value:[.28,.87,.083]},{t:2.17,value:[.32,.976,.093]},
        {t:2.71,value:[.398,1.225,.151]},{t:3.05,value:[.466,1.289,.239]},
        {t:3.53,value:[.486,1.326,.314]},{t:4.56,value:[.484,1.324,.4]},
        {t:5.36,value:[.518,1.148,.365]},{t:5.82,value:[.553,1.086,.285]},
        {t:6.35,value:[.509,1.066,.278]}
    ]),
    keyframes('actor.leftElbow',[{t:0,value:[.489,1.093,-.074]},{t:4.41,value:[.589,.972,.039]}]),
    keyframes('actor.leftElbowWeight',[{t:0,value:.56}]),
    keyframes('actor.leftRotation',[
        {t:0,value:palmOrientation([.1,-1,.07],[-1,.1,0])},
        {t:2.73,value:palmOrientation([.12,.41,.91],[-1,.04,.12])},
        {t:3.56,value:palmOrientation([-.04,.98,.25],[-1,.05,.15])},
        {t:4.82,value:palmOrientation([-.08,.835,.46],[-1,.01,.1])},
        {t:5.84,value:palmOrientation([-.14,-.11,1],[-.25,-.92,-.02])}
    ]),
    keyframes('actor.leftRotationWeight',[{t:0,value:0},{t:2.16,value:0},{t:2.97,value:1}]),
    keyframes('actor.leftGrip',[{t:0,value:.19},{t:2.91,value:.14},{t:3.95,value:.29},{t:4.84,value:.235},{t:5.58,value:.09}])
)
export default validate({...shot,tracks:[...motion.tracks]})
