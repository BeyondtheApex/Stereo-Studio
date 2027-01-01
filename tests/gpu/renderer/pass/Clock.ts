import {session,type Pipeline} from 'studio/session'
import {Renderer} from 'studio/renderer'
import {screen,compose} from 'studio/shaders'
import {build} from './Program.js'
import {settings} from './settings.js'

function reader(name:string):Pipeline {
  const g=new Renderer()
  const shape={width:32,height:16,format:'rgba8-unorm',semantic:'linear'} as const
  const filtered=g.externalImage('shared',shape)
  const stats=g.externalBuffer('sum',16)
  const view=g.image('output',shape)
  g.draw({name:'monitor',vertex:g.bind(screen,{},{}),fragment:g.bind(compose,{filtered,stats},{}),
    vertices:3,colors:[{view}]})
  return {name,trigger:'display',graph:g.plan({frame:{view,readback:true}}),
    links:['shared','sum'].map(port=>({input:port,producer:'camera',output:port,selection:'latest',
      maxAgeUs:140000}))}
}
const mode:string=settings.stages[0]
const queue=mode==='prism'||mode==='relay'?mode:undefined
export default session([
  {name:'camera',trigger:'fixed',frequencyHz:15,graph:build({layers:2,stages:[queue??'pigment'],
    separate:!!queue,batchWidth:1,publish:true})},
  reader('monitor'),reader('second'),
  {name:'stereo',trigger:'event',event:'picture',graph:build({layers:2,stages:[queue??'duet']})},
  {name:'shared',trigger:'event',event:'picture',graph:build({layers:2,stages:['common']})},
  {name:'four',trigger:'event',event:'inspect',graph:build({layers:4,stages:[queue??'duet'],separate:!!queue})}
])
