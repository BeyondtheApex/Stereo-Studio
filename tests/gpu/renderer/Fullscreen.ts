import {Renderer} from '../../../authoring/renderer.js'
import {screen,invert} from 'studio/shaders'
const g=new Renderer()
const settings={format:'rgba8-unorm',width:7,height:5,semantic:'linear'} as const
const source=g.image('input',{...settings,initial:Array.from({length:35},(_,i)=>0xff000000+i*0x10003)})
const target=g.image('negative',settings)
if(false){
    // @ts-expect-error A scene property cannot be imported from the renderer SDK.
    g.rigidBody('missing')
    // @ts-expect-error Image ports cannot take buffers.
    g.bind(invert,{inputColor:g.buffer('data',4)},{})
    // @ts-expect-error Declared resource names must match the Slang entry.
    g.bind(invert,{wrong:source},{})
}
g.draw({name:'invert',vertex:g.bind(screen,{},{}),fragment:g.bind(invert,{inputColor:source},{}),
    vertices:3,colors:[{view:target}]})
export default g.plan({image:{view:target,readback:true}})
