import {axisAngle,ensemble,graph,keyframes,parallel,scene,skeleton,type Vec3,dolly,schedule,
        bodyAnchor,box,dynamic,world} from '../authoring/sdk.js'
import {studio} from '../authoring/studio.js'
import {rig} from '../authoring/rig.js'
import {blink,expression,face,smile} from '../authoring/motionlib/expressions.js'
import {fingerWindows,palmOrientation,placePalm} from '../authoring/motionlib/palms.js'
import {bench,house,lantern,blackwood} from './sets/moon-house.js'
import {paper} from './styles/moon-paper.js'
import {contactShadows} from './styles/contact-light.js'

// 潮灯. A paper globe, a floating plinth, two hands and an open window.
const end=8.4
const rail=dynamic(box([0,.986,.343],[.49,.036,.104],blackwood),.328,false)
const waypoint=(t:number,position:Vec3,yaw=0)=>({t,position,rotation:axisAngle([0,1,0],yaw)})
export const set=world({
    physics:{table:bench},scenery:house(),objects:{rail},parts:{rail:lantern()},
    lights:{focus:[0,1.11,.29],halfWidth:1.98,points:[
        {body:'rail',at:[0,.142,0],rgb:[1,.352,.104],radius:.115,power:.051},
        {at:[-.612,1.551,.521],rgb:[.94,.312,.147],radius:.26,power:.037},
        {at:[.486,1.38,-.292],rgb:[.191,.51,1],radius:.21,power:.044}
    ]},
    drives:[{body:'rail',start:0,end,maxForce:15,maxTorque:.45,frequencyHz:6,dampingRatio:.94,keys:[
        waypoint(0,rail.center),waypoint(1.82,rail.center),
        waypoint(2.6,[-.016,1.112,.371],-.106),waypoint(3.24,[-.011,1.131,.393],-.138),
        waypoint(4.12,[.051,1.161,.453],.162),waypoint(5.4,[.023,1.045,.532],.071),
        waypoint(5.87,[.021,1.03,.542],.064),waypoint(6.77,[.012,1.044,.584],.034),
        waypoint(7.73,[-.046,1.147,.685],-.238),waypoint(end,[-.054,1.163,.706],-.412)
    ]}]
})
const globe=bodyAnchor(set,'rail',{space:'body',offset:[0,.142,0]})
const wick=bodyAnchor(set,'rail',{space:'body',offset:[0,.271,0]})
const front=bodyAnchor(set,'rail',{space:'body',offset:[0,.142,.08]})
const eyes={actor:'$lead',point:'eyes'} as const
const along:Vec3=[0,0,1],normal:Vec3=[0,1,0]
const follow=(hand:'left'|'right',s:number,delay:number)=>({
    actor:'$lead',hand,
    target:bodyAnchor(set,'rail',{space:'body',offset:[s*.18,.046,-.045]}),
    surface:{gap:.00068,travel:.012,fingers:1},
    rotation:palmOrientation(along,normal),start:.74+delay,end:6.71+delay,fadeIn:.863,fadeOut:.816
} as const)
const free=(hand:'left'|'right',s:number,delay:number)=>{
    const key=(t:number,x:number,y:number,z:number,turn=0)=>({
        t,at:[s*x,y,z] as Vec3,along:[s*turn,0,1] as Vec3,normal,reach:1
    })
    return placePalm(hand,[
        key(0,.327,1.003,.28,.06),key(.39+delay,.313,1.025,.272,.107),
        key(.92+delay,.26,1.108,.304,-.19),key(1.47+delay,.184,1.099,.326,-.06),
        key(4.12,.212,1.149,.426),key(5.79,.193,1.135,.47),
        key(6.38+delay,.228,1.215,.44,-.138),key(6.91+delay,.31,1.164,.374,-.18),
        key(7.68+delay,.336,1.034,.311,.15),key(end,.331,1.002,.315,.041)
    ])
}
const cast=ensemble({},[
    {from:'$lead',...wick,start:0,end:1.985,weight:1},
    {from:'$lead',...globe,start:1.985,end:7.64,transition:.71,weight:.961,fadeOut:.54}
],{
    reaches:[follow('left',1,0),follow('right',-1,.118)],
    framing:[
        {start:0,end:2.91,fadeIn:.79,fadeOut:.87,pivot:globe,focus:front,convergence:globe},
        {start:2.91,end:5.47,fadeIn:.8,fadeOut:.64,pivot:globe,second:eyes,mix:.43,focus:globe},
        {start:5.47,end,fadeIn:.87,pivot:globe,second:eyes,mix:.33,focus:eyes,convergence:globe}
    ]
})
const shader=paper()
export default scene({...studio,cast,world:set,history:0,on:[],duration:end,samples:4,
    timeline:[{t:0,position:[-.316,1.012,.274],grip:false}],
    sequence:schedule({markers:[{at:1.75,name:'contact'},{at:2.65,name:'light'},
        {at:4.12,name:'turn'},{at:5.9,name:'send'},{at:6.84,name:'drift'}]}),
    skeleton:skeleton(rig,{expressions:face(rig,[
        ...blink(.49,.19),expression(1.54,{browRaiseLeft:.54,browRaiseRight:.39},.22,.31,.68),
        ...blink(2.063,.165),smile(2.67,.56,1.04),...blink(3.62,.178),
        expression(4.53,{browRaiseLeft:.27,browRaiseRight:.43},.28,.16,.63),
        ...blink(5.344,.203),smile(6.32,.84,1.26),...blink(7.241,.203)
    ])}),
    motion:parallel(
        free('left',1,0),free('right',-1,.118),
        fingerWindows('left',[{from:1.42,closed:1.932,release:5.39,open:6.14}]),
        fingerWindows('right',[{from:1.538,closed:2.05,release:5.508,open:6.258}]),
        keyframes('actor.reachAssist',[{t:0,value:1}]),
        keyframes('actor.reachReserve',[{t:0,value:.025}]),
        keyframes('actor.reachBend',[{t:0,value:.49}]),
        keyframes('actor.leftElbow',[{t:0,value:[.496,1,-.037]},{t:4.15,value:[.517,1.042,.043]}]),
        keyframes('actor.rightElbow',[{t:0,value:[-.471,1,-.037]},{t:4.15,value:[-.514,1.029,.058]}]),
        keyframes('actor.leftElbowWeight',[{t:0,value:.58}]),
        keyframes('actor.rightElbowWeight',[{t:0,value:.64}]),
        keyframes('actor.trackEyes',[{t:0,value:true}]),
        keyframes('actor.lookWeight',[{t:0,value:.76}]),
        keyframes('actor.lookAt',[{t:0,value:[0,1.138,.341]},{t:6.4,value:[0,1.247,.74]},
            {t:7.31,value:[-.167,1.405,1.072]},{t:end,value:[-.497,1.773,2.562]}]),
        keyframes('light.direction',[{t:0,value:[-.76,.72,.584]}]),
        keyframes('light.power',[{t:0,value:1.147}]),
        keyframes('light.color',[{t:0,value:[1,.803,.707]}]),
        keyframes('light.ambient',[{t:0,value:.484}]),
        keyframes('light.sky',[{t:0,value:[.424,.715,1.16]}]),
        keyframes('light.rim',[{t:0,value:1.52}]),
        keyframes('style.glow',[{t:0,value:.133},{t:1.842,value:.257},{t:3.135,value:.141},
            {t:4.47,value:.183},{t:5.796,value:.123},{t:7.45,value:.221}]),
        keyframes('style.saturation',[{t:0,value:.827}]),
        keyframes('style.vignette',[{t:0,value:.334}]),
        keyframes('style.exposure',[{t:0,value:.01},{t:1.97,value:-.098},{t:4.15,value:.049},{t:end,value:.089}]),
        keyframes('style.contrast',[{t:0,value:1.06}]),
        keyframes('style.blur',[{t:0,value:3.5},{t:1.65,value:4.81},{t:3.62,value:2.062},{t:end,value:3.24}]),
        keyframes('camera.ipd',[{t:0,value:.057},{t:1.47,value:.032},{t:3.75,value:.052},{t:6.52,value:.06}]),
        dolly([
            {t:0,at:[-.088,1.278,.257],yaw:.246,pitch:.172,distance:2.25,fov:31},
            {t:.994,at:[-.033,1.157,.281],yaw:.413,pitch:.269,distance:1.171,fov:26.64},
            {t:1.867,at:[-.011,1.119,.304],yaw:.407,pitch:.174,distance:.939,fov:24.5},
            {t:2.74,at:[.021,1.246,.344],yaw:.311,pitch:.042,distance:1.15,fov:26.3},
            {t:3.752,at:[.009,1.355,.316],yaw:-.186,pitch:.114,distance:1.895,fov:30.4},
            {t:4.98,at:[.016,1.294,.346],yaw:-.498,pitch:.276,distance:1.84,fov:30.2},
            {t:5.924,at:[.021,1.216,.487],yaw:-.658,pitch:.437,distance:1.882,fov:32},
            {t:7.01,at:[.022,1.252,.292],yaw:-.434,pitch:.062,distance:2.1,fov:32},
            {t:end,at:[-.037,1.349,.363],yaw:-.343,pitch:.018,distance:2.394,fov:31}
        ])
    ),
    shading:shader,nodes:graph(g=>{
        const body=g.skin('operator')
        const lit=contactShadows(g,g.surface('stage',body,g.shadow('key',body)),shader.filters)
        g.display('monitor',g.film('stock',g.custom('style',g.grade('grade',g.glow('glow',lit)))))
        g.capture('raw',lit)
    })
})
