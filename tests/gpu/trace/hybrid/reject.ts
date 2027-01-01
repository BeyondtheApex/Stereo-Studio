import {triangleScene,type Scene,type Batch} from '../../../../authoring/standard/index.js'
import {setup} from './setup.js'

export function exercise(){
    const {g,surface}=setup()
    const reject=(label:string,scene:Scene,mask=255)=>{
        try{triangleScene(g,'invalid',scene,{mode:'fixed',mask:()=>mask})}
        catch(e){if(e instanceof Error&&e.message.includes(label))return;throw e}
        throw Error('Accepted invalid AS '+label)
    }
    const batch=surface.batches[0]!
    const part=(patch:Partial<Batch>)=>({...surface,batches:[{...batch,...patch}]})
    reject('Missing triangle',{...surface,batches:[]})
    reject('triangle range',part({vertices:5}))
    reject('triangle range',part({firstVertex:6}))
    reject('index outside',part({indices:batch.geometry}))
    reject('triangle topology',part({topology:'lines'}))
    reject('Transparent',part({material:{...batch.material,mode:'alpha'}}))
    reject('instance range',part({firstInstance:1}))
    reject('instance range',{...surface,batches:[batch,{...batch,firstVertex:0}]})
    reject('initial standard',{...surface,instances:g.externalBuffer('external',256)})
    reject('ray mask',surface,256)
    const rows=[...g.describe(surface.instances).initial!]
    for(const id of [0,0x1000000,rows[29]!]){
        rows[32+29]=id
        reject('object id',{...surface,instances:g.buffer('wrong'+id,256,rows)})
    }
    // @ts-expect-error Only the declared acceleration build modes are legal.
    if(false)triangleScene(g,'invalid',surface,{mode:'automatic'})
    // @ts-expect-error Instances require a buffer, never an image.
    if(false)triangleScene(g,'invalid',{...surface,instances:batch.maps.baseMap},{mode:'fixed'})
}
