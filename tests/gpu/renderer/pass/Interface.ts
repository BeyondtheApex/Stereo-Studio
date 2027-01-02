import {Renderer} from 'studio/renderer'
import {apply,type Textures} from './filters/index.js'
declare const input:Textures
const g=new Renderer()
apply(g,'one',{mode:'pigment',views:[{...input,id:'A'}]})
apply(g,'two',{mode:'duet',views:[{...input,id:'B'}],batchWidth:2})
apply(g,'shared',{mode:'common',input})
apply(g,'named',{mode:'glaze',views:[{...input,id:'A'}]})
// @ts-expect-error A named stereo pass still requires explicit views.
apply(g,'invalidNamed',{mode:'echo',input})
// @ts-expect-error Each temporal stream needs a stable ID.
apply(g,'missing',{mode:'duet',views:[input]})
// @ts-expect-error A texture cannot carry counter data.
apply(g,'wrong',{mode:'common',input:{...input,counters:input.source}})
// @ts-expect-error Unknown option.
apply(g,'option',{mode:'common',input,intensity:3})
// @ts-expect-error A string is not an encoded intensity.
apply(g,'value',{mode:'common',input,strength:'green'})
