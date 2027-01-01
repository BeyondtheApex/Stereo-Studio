import {Renderer} from '../../../authoring/renderer.js'
import {probe,lower} from 'studio/shaders'

const g=new Renderer()
const format={width:1,height:1,format:'rgba8-unorm',semantic:'linear'} as const
const sources=[g.externalImage('page.a',format),g.externalImage('page.b',format)]
// A non-variable array may have bindings above it. A raw-plan negative
// case later attempts to add a variable count to this inactive pass.
const alternate=g.table(sources,{capacity:9,partial:true})
const discarded=g.buffer('discarded',12)
g.dispatch('alternate',g.bind(lower,{pages:alternate,results:discarded},{active:sources.length}),[3,1,1])
const pages=g.table(sources,{capacity:9,variable:5,partial:true,updateAfterBind:true})
const results=g.buffer('results',12)
g.dispatch('probe',g.bind(probe,{pages,results},{active:sources.length}),[3,1,1])
export default g.plan({results:{view:results,readback:true}})
