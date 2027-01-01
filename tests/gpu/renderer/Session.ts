import {Renderer} from '../../../authoring/renderer.js'
import {session,viewBatches} from '../../../authoring/session.js'
import {screen,invert} from 'studio/shaders'
import original from './Produce.js'

const opts={format:'rgba8-unorm',width:7,height:5,semantic:'linear'} as const
function filter(){
    const g=new Renderer()
    const inputColor=g.externalImage('image',opts)
    const output=g.image('destination',opts)
    g.draw({name:'invert',vertex:g.bind(screen,{},{}),fragment:g.bind(invert,{inputColor},{}),
        vertices:3,colors:[{view:output}]})
    return g.plan({color:{view:output},cpu:{view:output,readback:true}})
}
const views=viewBatches([[{id:'left'},{id:'right'},{id:'monitor'}]],2)
if(views[0]?.mask!==3||views[1]?.mask!==0||views[1].views[0]?.id!=='monitor')throw Error('Broken view split')
const f=filter()
export default session([
    {name:'overlay',trigger:'display',graph:f,links:[
        {input:'image',producer:'display',output:'color',selection:'current'}]},
    {name:'display',trigger:'display',graph:f,links:[
        {input:'image',producer:'camera',output:'screen',selection:'latest',maxAgeUs:80000,initial:'empty'}]},
    {name:'camera',trigger:'fixed',frequencyHz:15,graph:original},
    {name:'echo',trigger:'display',graph:f,links:[
        {input:'image',producer:'echo',output:'color',selection:'previous',initial:'empty'}]},
    {name:'photo',trigger:'progressive',event:'shutter',iterations:3,budgetUs:400,graph:f,links:[
        {input:'image',producer:'display',output:'color',selection:'current'}]},
    {name:'quick',trigger:'event',event:'shutter',graph:f,links:[
        {input:'image',producer:'display',output:'color',selection:'current'}]},
    {name:'exact',trigger:'event',event:'replay',graph:f,links:[
        {input:'image',producer:'camera',output:'screen',selection:'exact'}]}
])
