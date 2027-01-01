import type {Entry,Bindings,Invocation} from './shading.js'
import type {Kernel,ImageKind,Reads,Divisor} from './filters.js'

type Fragment=Entry<'filter'>&{readonly inputs:Reads;readonly output:ImageKind}
export type Raster<I extends Reads=Reads,O extends ImageKind=ImageKind,D extends Divisor=Divisor>=
    Omit<Kernel<I,O,D>,'name'>&{readonly call:Invocation<'filter'>}
export type RasterLibrary=Readonly<Record<string,Raster>>
export type Contracts<D extends RasterLibrary>={readonly [K in keyof D]:Kernel<D[K]['inputs'],D[K]['output'],D[K]['divisor']>&{readonly name:K}}

/** Resource order and output kind come from the Slang signature. */
export function raster<const E extends Fragment>(program:E,
        values:Bindings<NoInfer<E>>):Raster<E['inputs'],E['output'],1>
export function raster<const E extends Fragment,const D extends Divisor>(program:E,
        values:Bindings<NoInfer<E>>,divisor:D):Raster<E['inputs'],E['output'],D>
export function raster<const E extends Fragment>(program:E,
        values:Bindings<NoInfer<E>>,divisor:Divisor=1):Raster<E['inputs'],E['output']>{
    const {inputs,output}=program
    return {inputs,output,divisor,call:{program,values}}
}
