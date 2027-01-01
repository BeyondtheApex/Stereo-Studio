// Source positions exist only during offline publication. The builder supplies
// a per-invocation weak table so even frozen values keep their original shape.
interface Sources {
    declare(value:object,from?:object):void
    context(error:Error,value:object,scope:string,pointer?:string):void
}
const key=Symbol.for('studio.authoring.locations')
function locations(){
    return (globalThis as Record<symbol,Sources|undefined>)[key]
}
export function declared<T extends object>(value:T,from?:object):T {
    locations()?.declare(value,from)
    return value
}
export function report(error:unknown,value:unknown,scope:string,pointer?:string):never {
    if(error instanceof Error&&value&&typeof value==='object')
        locations()?.context(error,value,scope,pointer)
    throw error
}
export function atDeclaration<T>(value:unknown,scope:string,operation:()=>T):T {
    try{return operation()}catch(error){return report(error,value,scope)}
}
