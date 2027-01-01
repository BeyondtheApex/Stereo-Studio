import {Renderer} from '../../../authoring/renderer.js'
import {patch} from 'studio/shaders'

function make(seed:boolean){
    const g=new Renderer(),result=g.buffer('result',76)
    if(seed)g.copy('initialize',g.buffer('input',76,Array.from({length:19},(_,i)=>i)),result)
    g.elements('inPlace',g.bind(patch,{result},{scale:3,bias:7}),19)
    return g.plan({numbers:{view:result,readback:true}})
}
let rejected=false
try{make(false)}catch(e){rejected=String(e).includes('uninitialized read')}
if(!rejected)throw Error('Accepted a read/write kernel without its input version')
export default make(true)
