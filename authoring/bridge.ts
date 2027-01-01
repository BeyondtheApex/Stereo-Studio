/** Optional application glue. The same declarations can be imported
 * separately by a pure Renderer program and a graphics-free Runtime program. */
export interface Rows {
    name:string;layout:string;stride:number;capacity:number
}

export function records<const L extends Rows>(spec:L){
    const {name,layout,stride,capacity}=spec
    if(![name,layout].every(x=>/^[A-Za-z_][A-Za-z0-9_.-]{0,63}$/.test(x))||
        !Number.isInteger(stride)||stride<=0||stride>16384||stride%4||!Number.isInteger(capacity)||capacity<1||
        capacity>1048576||stride*capacity>2**30)throw Error('Invalid stream shape '+name)
    return Object.freeze({
        ...spec,
        input:<V>(graph:{externalBuffer(name:string,bytes:number):V},port:string=name)=>graph.externalBuffer(port,stride*capacity),
        counted<V>(graph:{externalBuffer(name:string,bytes:number):V},port:string=name,length:string=port+'.length'){
            if(port===length)throw Error('Count and records need distinct ports')
            return {records:graph.externalBuffer(port,stride*capacity),length:graph.externalBuffer(length,4),capacity,stride}
        },
        column(entries:readonly {owner:number;words:readonly number[]}[]){
            if(entries.length>capacity||entries.some(row=>row.words.length*4!==stride))
                throw Error('Incompatible record size for '+name)
            return {name,layout,stride,capacity,owners:entries.map(r=>r.owner),words:entries.flatMap(r=>r.words)}
        }
    })
}
