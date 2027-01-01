import {Renderer} from '../../authoring/renderer.js'
import {session} from '../../authoring/session.js'
import {poses} from '../../authoring/solver.js'
import {compose} from '../../authoring/standard/output.js'
import {tiles} from './LiveSchema.js'
import {panel,paint,panelObject,panelImage,fullscreen,black,expose} from 'studio/shaders'

const frame={width:1920,height:1080,layers:2,format:'rgba16-float',semantic:'linear'} as const
const small={...frame,width:160,height:90,layers:1} as const
const print={...frame,width:320,height:180} as const
function lead(){
    const g=new Renderer()
    const color=g.image('color',frame)
    const depth=g.image('depth',{...frame,format:'depth32-float',semantic:'depth'})
    g.draw({name:'panel',vertices:6,instances:tiles.capacity,mask:3,
        vertex:g.bind(panel,{tiles:tiles.input(g),poses:poses(g)},{}),
        fragment:g.bind(paint,{},{}),colors:[{view:color}],depth:{view:depth}})
    return g.plan({film:{view:color},depth:{view:depth}})
}
function finder(width:number,height:number){
    const g=new Renderer()
    const source=g.externalImage('film',frame)
    const view=g.image('positive',{...small,width,height})
    compose(g,{name:'left',source,destination:view,order:[0]})
    return g.plan({view:{view}})
}
function monitor(){
    const g=new Renderer()
    const source=g.externalImage('film',frame)
    const card=g.externalImage('finder',small)
    const destination=g.image('desktop',{...small,width:960,height:540})
    compose(g,{name:'right',source,destination,order:[1]})
    compose(g,{name:'inset',source:card,destination,load:true,blend:true,opacity:.5,
        viewport:{x:20,y:20,width:320,height:180}})
    g.draw({name:'object',vertices:6,vertex:g.bind(panelObject,{},{}),
        fragment:g.bind(panelImage,{card,edge:'linear-clamp'},{}),colors:[{view:destination,load:'load'}]})
    return g.plan({composed:{view:destination}})
}
function camera(){
    const g=new Renderer()
    const shot=g.externalImage('film',frame)
    const history=g.externalImage('history',print)
    const view=g.image('linear',print)
    g.draw({name:'expose',vertices:3,mask:3,vertex:g.bind(fullscreen,{},{}),
        fragment:g.bind(expose,{shot,history},{}),colors:[{view}]})
    return g.plan({sum:{view},photo:{view,readback:true}})
}
function seed(){
    const g=new Renderer()
    const card=g.image('card',small),film=g.image('film',print)
    for(const [name,view,mask] of [['card',card,0],['film',film,3]] as const)
        g.draw({name,vertices:3,mask,vertex:g.bind(fullscreen,{},{}),fragment:g.bind(black,{},{}),colors:[{view}]})
    return g.plan({card:{view:card},film:{view:film}})
}
const current={input:'film',producer:'front',output:'film',selection:'current'} as const
export default session([
    {name:'front',trigger:'display',graph:lead(),slots:4},
    {name:'finder',trigger:'fixed',frequencyHz:15,graph:finder(160,90),links:[current]},
    {name:'monitor',trigger:'display',graph:monitor(),links:[current,
        {input:'finder',producer:'finder',output:'view',selection:'latest',initial:'blackCard',maxAgeUs:80000}]},
    {name:'meter',trigger:'event',event:'local.a',graph:finder(32,18),links:[current]},
    {name:'camera',trigger:'progressive',event:'local.fire',iterations:2,budgetUs:400,finalReadback:true,graph:camera(),links:[
        current,{input:'history',producer:'camera',output:'sum',selection:'previous',initial:'emptyFilm'}]},
    {name:'seed',trigger:'display',graph:seed()}
])
