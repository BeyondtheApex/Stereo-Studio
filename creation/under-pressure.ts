import {ensemble,keyframes,overrideTracks,validate,dolly,handPressure} from '../authoring/sdk.js'
import magnet from './magnet.js'

// Follow the moving grip across the tabletop, then pull back for the release.
// The new shot shares the forces, joint drives, actor and button edges.
const grip={actor:'$lead',point:'rightHand',offset:[0,-.043,.047]} as const
const cast=ensemble({},[],{framing:[
    {start:0,end:3.47,fadeIn:.73,fadeOut:.77,pivot:grip,
        focus:{...grip,offset:[0,-.024,.082]},convergence:grip},
    {start:5.47,end:magnet.duration,fadeIn:.68,focus:{actor:'$lead',point:'eyes'}}
]})
const motion=overrideTracks({duration:magnet.duration,tracks:magnet.tracks??[]},
    keyframes('contact.pressure',[
        {t:0,value:.56},{t:1.04,value:.83},{t:1.58,value:.72},
        {t:2.05,value:1},{t:2.57,value:.86},{t:2.95,value:1}
    ]),
    keyframes('style.blur',[{t:0,value:3.6},{t:1.04,value:4},{t:2.26,value:3.2},
        {t:3.32,value:1.4},{t:5.43,value:2.1},{t:6.35,value:4.6}]),
    keyframes('camera.ipd',[{t:0,value:.046},{t:1,value:.022},{t:2.72,value:.022},{t:3.84,value:.06}]),
    dolly([
        {t:0,at:[-.27,1.135,.316],yaw:.473,pitch:.264,distance:1.07,fov:31},
        {t:.91,at:[-.27,1.087,.32],yaw:.366,pitch:.14,distance:.61,fov:26},
        {t:1.84,at:[-.191,1.266,.32],yaw:-.105,pitch:.045,distance:.516,fov:24},
        {t:2.53,at:[-.15,1.274,.343],yaw:-.452,pitch:-.047,distance:.48,fov:23},
        {t:3.42,at:[.034,1.28,.32],yaw:-.165,pitch:.07,distance:1.71,fov:32},
        {t:4.73,at:[.16,1.236,.416],yaw:.24,pitch:.243,distance:1.88,fov:31},
        {t:6.35,at:[.043,1.344,.276],yaw:.436,pitch:.12,distance:2.053,fov:31}
    ])
)
export default validate({...magnet,cast,world:handPressure(magnet.world!,{preload:.00138}),
    tracks:[...motion.tracks]})
