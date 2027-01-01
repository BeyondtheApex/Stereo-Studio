import {behaviors,restoreProperty,scene,setProperty,when,schedule} from '../../authoring/sdk.js'
import fit from './surface-fit.js'

// The physical bar keeps moving when either animation clock holds or reverses.
// The lead changes clip at 1 s of animation. Device leases use transport time.
const cast=fit.cast!
export default scene({...fit,
    cast:{...cast,roles:cast.roles.map(role=>({...role,time:[
        {at:0,animation:0},{at:.5,animation:1},{at:1,animation:1},
        {at:1.5,animation:.5},{at:2,animation:2}
    ]}))},
    skeleton:{...fit.skeleton,clips:[
        {clip:0,start:0,end:1,speed:0,offset:.5,includeEnd:false},
        {clip:'walk',start:1,end:2,speed:-.5,offset:.75}
    ]},
    sequence:schedule({
        time:[{at:0,animation:0},{at:.5,animation:1},{at:.75,animation:1},
              {at:1,animation:1.5},{at:1.5,animation:.5},{at:2,animation:2}],
        ownership:[{at:.25,until:.75,owner:'replay'},{at:.75,until:1,owner:'unavailable'},
                   {at:1.25,until:1.75,owner:'replay'}],
        sampling:'linear',
        replay:[
            {at:.25,position:[-.26,1.18,.269],grip:false,recordedAt:.32},
            {at:.5,position:[-.24,1.21,.279],grip:false,recordedAt:.22},
            {at:1.25,position:[-.27,1.19,.284],grip:false},
            {at:1.5,position:[-.25,1.21,.270],grip:false}
        ],
        left:{
            ownership:[{at:.5,until:1.25,owner:'replay'}],
            replay:[{at:.5,position:[.21,1.19,.26],grip:false}]
        },
        markers:[{at:.25,name:'first'},{at:.5,name:'both',capture:true},
                 {at:.75,name:'lost'},{at:1,name:'resume'},{at:1.25,name:'swap',capture:true},
                 {at:1.5,name:'reverse'},{at:1.75,name:'release'}]
    }),
    behaviors:behaviors(
        when({event:'marker',marker:'both',owner:'replay'},setProperty('actor.yaw',.06,'other')),
        when({event:'marker',marker:'resume',owner:'timeline'},restoreProperty('actor.yaw','other')),
        when({event:'marker',marker:'swap',owner:'replay'},setProperty('light.power',1.22)),
        when({event:'marker',marker:'release',owner:'timeline'},restoreProperty('light.power'))
    )
})
