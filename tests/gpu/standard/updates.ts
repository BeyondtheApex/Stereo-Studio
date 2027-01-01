import {Renderer} from '../../../authoring/renderer.js'
import {edits,packParameters,type Table,type V4} from '../../../authoring/standard/records.js'

const sample={format:'rgba8-unorm',semantic:'linear',width:1,height:1} as const
const first=packParameters({base:[.25,.5,1,1]})
const green=packParameters({base:[.025,.9,.025,1],roughness:.68})
export function produce(change?:V4){
    const g=new Renderer()
    const base:Table={stride:64,words:[...first,...green]}
    const table=g.buffer('table',128)
    if(change){
        // A private new version receives a single edited material. Copy the
        // unchanged suffix on the GPU. The previous version may still be live.
        const source=g.externalBuffer('previous',128)
        const next:Table={stride:64,words:[...packParameters({base:change}),...green]}
        const batches=edits(base,next),row=batches[0]
        if(batches.length!==1||!row||row.offset!==0||row.words.length!==16)throw Error('Unexpected updates')
        g.copy('patch',g.buffer('edits',64,row.words),g.slice(table,row.offset,64))
        g.copy('keep',g.slice(source,64,64),g.slice(table,64,64))
    }else g.copy('seed',g.buffer('initial',128,base.words),table)
    const paint=g.image('paint',sample)
    g.copy('texture',g.image('pixel',{...sample,initial:[change?0xff80ff80:0xffff80ff]}),paint)
    return g.plan({table:{view:table},paint:{view:paint}})
}
