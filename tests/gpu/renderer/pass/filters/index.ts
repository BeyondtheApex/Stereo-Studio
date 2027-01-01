/** Public interface of the example filter package. No binary dependency. */
import type {Renderer,View,PassPackage} from 'studio/renderer'

export type FilterMode='pigment'|'duet'|'common'|'prism'|'relay'
export type Textures=Readonly<{
  source:View<'image'>;target:View<'image'>;guide:View<'buffer'>;counters:View<'buffer'>
}>
type Stereo=Readonly<{mode:'pigment'|'duet'|'prism'|'relay';views:readonly (Textures&{id:string})[];batchWidth?:1|2}>
type Shared=Readonly<{mode:'common';input:Textures}>
type Options=Readonly<{
  /** Per-stage green intensity from 0 to 63. Defaults to 7. */
  strength?:number
  /** Test the recovery path after recording an eye, before queue submission. */
  interrupt?:{sequence:number;eye:number}
  queueFault?:{sequence:number;behavior:1|2|3|4|5}
}>

/** Process a shared image once or a set of independently identified views.
 * Pigment is single-view. Duet accepts batches of up to two. */
export function apply(g:Renderer,name:string,args:(Stereo|Shared)&Options){
  const {mode,strength=7,interrupt,queueFault}=args
  if(!Number.isInteger(strength)||strength<0||strength>63)throw Error('invalid filter strength')
  const queue=mode==='prism'||mode==='relay'
  const extension:PassPackage={name:mode,manifest:'filters/'+mode+'/pass.json',contract:17,configVersion:2,
    ...(queue?{execution:'external' as const}:{}),
    views:{mode:mode==='common'?'independent':mode==='pigment'?'single':'batch',
      history:mode!=='common',maxBatch:mode==='duet'||queue?2:1}}
  const inputs:readonly (Textures&{id?:string})[]=args.mode==='common'?[args.input]:args.views
  g.external({name,extension,config:queue?
    [strength,queueFault?.sequence??0,queueFault?.behavior??0]:[strength,interrupt?.sequence??0,interrupt?.eye??0],
    batchWidth:args.mode==='common'?1:args.batchWidth,
    bindings:inputs.map(({source,guide,target,counters,id})=>({id,ports:{
      source:{view:source,access:'sample'},guide:{view:guide,access:'read'},
      target:{view:target,access:'write'},counters:{view:counters,access:'write'}
    }}))})
}
