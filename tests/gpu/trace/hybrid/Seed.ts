import {Renderer} from '../../../../authoring/renderer.js'
const g=new Renderer()
const image={width:32,height:16,format:'rgba32-float',semantic:'linear'} as const
const initial=g.image('empty',{...image,initial:Array(image.width*image.height*4).fill(0)})
const destination=g.image('destination',image)
g.copy('initialize',initial,destination)
export default g.plan({zero:{view:destination}})
