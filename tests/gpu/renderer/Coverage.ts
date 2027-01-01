import {Renderer,validateRenderer} from '../../../authoring/renderer.js'
import {session} from '../../../authoring/session.js'
import {sampleTriangle,cover,level,planeTriangle} from 'studio/shaders'

function attachments(mode:'first'|'min-or-first'){
    const g=new Renderer()
    const size={width:64,height:32,layers:2}
    const hdr={...size,format:'rgba8-unorm',semantic:'display'} as const
    const id={...size,format:'r32-uint',semantic:'data'} as const
    const depth={...size,format:'depth32-float',semantic:'depth'} as const
    const color=g.image('color',hdr),tags=g.image('tags',id),z=g.image('z',depth)
    g.draw({name:'coverage',vertices:3,mask:3,
        vertex:g.bind(sampleTriangle,{},{}),fragment:g.bind(cover,{},{}),
        colors:[
            {view:g.image('samples',{...hdr,samples:4}),store:false,resolve:color},
            {view:g.image('objects',{...id,samples:4}),store:false,resolve:tags}],
        depth:{view:g.image('distance',{...depth,samples:4}),store:false,resolve:z,resolveMode:mode}})
    return g.plan({color:{view:color},tags:{view:tags,readback:true},depth:{view:z,readback:true}})
}
function textureGraph(){
    const g=new Renderer()
    const texture=g.externalImage('texture',{width:4,height:4,mips:3,format:'rgba8-srgb',semantic:'linear'})
    const row=g.image('row',{format:'rgba32-float',width:3,height:1,semantic:'linear'})
    g.draw({name:'readMips',vertices:3,colors:[{view:row}],
        vertex:g.bind(planeTriangle,{},{}),fragment:g.bind(level,{texture},{})})
    return g.plan({row:{view:row,readback:true}})
}
const graphs=[attachments('min-or-first'),attachments('first'),textureGraph()]
for(const defect of ['missing','format','samples','extent','slice','undefined','partial','msaa']){
    const graph=attachments('first')
    const step=graph.steps[0]!
    if(step.op!=='graphics')throw Error('Expected a draw')
    switch(defect){
        case 'missing':delete step.depth!.resolveMode;break
        case 'format':step.colors[0]!.resolve=step.colors[1]!.resolve!;break
        case 'samples':graph.resources[0]!.samples=4;break
        case 'extent':graph.resources[0]!.height=31;break
        case 'slice':step.depth!.resolve!.count=1;break
        case 'undefined':graph.outputs[0]!.view=step.colors[0]!.view;break
        case 'partial':step.mask=1;break
        case 'msaa':graph.resources[3]!.samples=2;break
    }
    try{validateRenderer(graph)}catch{continue}
    throw Error('Invalid resolve accepted '+defect)
}
export default session(graphs.map((graph,i)=>({name:'case'+i,graph,trigger:'display'})))
