/** Load a named, explicitly supplied file only during authoring.
 * Pass a parser to infer the result type without relying on Node globals. */
export function asset<T>(name:string,parse:(text:string)=>T):T{
    const get=Reflect.get(globalThis,Symbol.for('studio.textAsset')) as ((name:string)=>string)|undefined
    if(!get)throw new Error('Missing text asset provider')
    return parse(get(name))
}
