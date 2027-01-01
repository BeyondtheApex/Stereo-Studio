/** Public resource signatures are serialized separately from executable code. */
import type {FilterImage,FilterInput} from '../generated/wire.js'
import {checkStageInput} from '../generated/checks.cjs'
import {checkRecord} from '../record.js'
export type ImageKind=FilterImage
export type Reads=readonly [ImageKind]|readonly [ImageKind,ImageKind]|readonly [ImageKind,ImageKind,ImageKind]
export type Divisor=FilterInput['divisor']
export type Kernel<I extends Reads=Reads,O extends ImageKind=ImageKind,D extends Divisor=Divisor>={
    readonly name:string
    readonly inputs:I
    readonly output:O
    readonly divisor:D
}
export type FilterMap=Readonly<Record<string,Kernel>>
export function checkFilters(filters:FilterMap){
    checkRecord(checkStageInput,{version:1,params:[],filters},'shading')
    const seen=new Set<string>()
    for(const [name,pass] of Object.entries(filters)){
        const file=name.toLowerCase()
        if(!/^[A-Za-z]/.test(name)||seen.has(file)||name!==pass.name)
            throw new Error('Invalid filter signature '+name)
        seen.add(file)
    }
}
