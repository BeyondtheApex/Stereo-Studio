import {report} from './locations.js'
import type {Check} from './generated/checks.cjs'

// Preserve tuple lengths and discriminated unions for immutable author input.
export type Input<T> = T extends object ? {readonly [K in keyof T]:Input<T[K]>} : T

// Ajv puts the parent pointer in these three diagnostics. Append the final
// JSON Pointer token ourselves. Never put unbounded or raw control text
// from a mistyped key into the console.
export function checkRecord<T>(check:Check<T>,value:unknown,label:string):asserts value is T {
    if(check(value))return
    // A shape union can report both "expected string" and the exact
    // failing field inside the object the author actually supplied.
    let issue=check.errors?.[0]
    for(const entry of check.errors??[])
        if(!issue||entry.instancePath.length>issue.instancePath.length)issue=entry
    if(!issue)throw new Error(label+' failed contract validation')
    const params=issue.params
    const key=issue.keyword==='additionalProperties'?params.additionalProperty:
        issue.keyword==='required'?params.missingProperty:
        issue.keyword==='discriminator'?params.tag:undefined
    let path=label+issue.instancePath
    if(typeof key==='string'){
        const bounded=key.length>128?key.slice(0,128)+'…':key
        path+='/'+bounded.replaceAll('~','~0').replaceAll('/','~1')
    }
    const error=new Error(JSON.stringify(path).slice(1,-1)+' '+(issue.message??'failed contract validation'))
    report(error,value,'',issue.instancePath)
}
