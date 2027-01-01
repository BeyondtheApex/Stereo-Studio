import {Renderer} from '../../../authoring/renderer.js'
import {characters,type CharacterLayout} from '../../../authoring/standard/character.js'
import {unlit} from '../../../authoring/standard/templates.js'
import {layout as studio} from './Studio.js'

function reject(message:string,change:Partial<CharacterLayout>,short=false){
    const g=new Renderer()
    try{
        characters(g,'test',{...studio,...change},{
            template:()=>unlit,
            supply:(key,name,bytes)=>g.externalBuffer(name,bytes-(short&&key==='rest'?4:0))
        })
    }catch(e){
        if(String(e).includes(message))return
        throw e
    }
    throw Error('Invalid character contract accepted '+message)
}
export function contracts(){
    reject('dispatch differs',{groups:studio.groups-1})
    reject('Invalid character storage',{bytes:{...studio.bytes,shapeRows:studio.bytes.shapeRows-8}})
    reject('Invalid character storage',{bytes:{...studio.bytes,batches:32}})
    reject('Invalid character section',{actors:[studio.actors[0],studio.actors[0]]})
    reject('Invalid character section',{materials:[]})
    reject('Character range mismatch rest',{},true)
    for(const alias of [false,true]){
        const g=new Renderer()
        try{
            characters(g,'cast',studio,{template:()=>unlit,
                supply:(key,name,bytes)=>key!=='jointWorld'?g.externalBuffer(name,bytes):
                    alias?g.buffer('unrelated',bytes):g.slice(g.buffer(name,bytes+64),64,bytes)})
        }catch(e){
            if(String(e).includes('Incompatible character source cast.jointWorld'))continue
            throw e
        }
        throw Error('Wrong motion input accepted')
    }
    reject('Incompatible imported map',{materials:[{...studio.materials[0],normalMap:studio.materials[0].baseMap}]})
    // @ts-expect-error A new wire layout must not be silently interpreted as version one.
    reject('Unknown or empty character layout',{version:2})
}
