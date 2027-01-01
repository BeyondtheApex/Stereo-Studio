import {session} from '../../../../authoring/session.js'
import {triangleScene} from '../../../../authoring/standard/index.js'
import {setup} from './setup.js'
import {screen,integrate,shadeSurface,clearSky,
    accumulate,denoise,compose} from 'studio/shaders'

export function program(split:boolean){
    const {g,image,surface,views,guide,materials}=setup(split)
    const previous=g.externalImage('previous',image)
    const {world:scene,meshes,instances}=triangleScene(g,'world',surface,{mode:'fixed',mask:id=>id===911?1:2})
    const geometry=meshes[0]!.positions
    const sampleColor=g.image('sample',image)
    g.trace('illuminate',{
        generation:g.bind(integrate,{views,scene,previous,contribution:sampleColor},{}),
        misses:[g.bind(clearSky,{},{})],hits:[{closest:g.bind(shadeSurface,{geometry,materials,instances},{})}]
    },[image.width,image.height,1])
    const history=g.image('history',image)
    const filtered=g.image('filtered',image)
    const result=g.image('mixed',image)
    const grid=[Math.ceil(image.width/8),Math.ceil(image.height/8),1] as const
    g.dispatch('integrate',g.bind(accumulate,{sampleColor,previous,destination:history},{}),grid)
    g.dispatch('filter',g.bind(denoise,{radiance:history,guide,destination:filtered},{}),grid)
    g.draw({name:'compose',vertex:g.bind(screen,{},{}),vertices:3,colors:[{view:result}],
        fragment:g.bind(compose,{guide,radiance:filtered},{weight:.75})})
    const graph=g.plan({history:{view:history},samples:{view:history,readback:true},
        filtered:{view:filtered,readback:true},image:{view:result,readback:true},guide:{view:guide,readback:true}})
    const links=(producer:string)=>[{input:'previous',producer,output:'history',selection:'previous',initial:'empty'}] as const
    return session([
        {name:'preview',graph,trigger:'display',links:links('preview')},
        {name:'exposure',graph,trigger:'progressive',event:'capture',iterations:4,budgetUs:200,links:links('exposure')}
    ])
}
