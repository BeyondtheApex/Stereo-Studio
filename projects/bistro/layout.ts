// The same layout drives multiview rasterization, frame parameter packing,
// independent histories, binary-pass instances and layer-major readbacks.
import {views,lens,flags,full} from './views.ts'

const mode=process.argv[2]
if(!['mono','stereo','project'].includes(mode))throw Error('Invalid layout')
const list=views(mode==='project'?undefined:mode==='stereo')
if(!list.length||new Set(list.map(v=>v.id)).size!==list.length)throw Error('Duplicate or empty views')
if(list.some(v=>!Number.isFinite(v.offset)))throw Error('Invalid eye separation')
console.log(JSON.stringify({views:list,vr:list.length>1,lens,flags,full}))
