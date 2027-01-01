// Independent JSON corpus through standalone Ajv and generated native readers.
import assert from 'node:assert/strict'
import {spawnSync} from 'node:child_process'
import check from '../../authoring/generated/checks.cjs'
import fs from 'node:fs'

export const sample={
    version:1,
    pipelines:[{
        name:'stereo',grouping:'strict',
        views:[{name:'L',source:'scene',sourceIndex:0},{name:'R',source:'scene',sourceIndex:1}],
        groups:[{views:['L','R']}], outputs:[{name:'screen',stage:'display'}]
    },{
        name:'aux',grouping:'auto',views:[{name:'aux',source:'camera',camera:{fov:52}}],
        width:320,height:240,outputs:[{name:'linear',stage:'linear'}]
    }],
    targets:[{name:'window',kind:'window',format:'negotiated',color:'display-srgb',layers:1}],
    bindings:[{pipeline:'stereo',view:'L',output:'screen',target:'window',conversion:'present'}]
}
const tests=[]
function fixture(type,data,ok,reason){
    const verifier=check['check'+type]
    assert.equal(verifier(data),ok,reason+' '+JSON.stringify(verifier.errors))
    tests.push({type,data,ok,reason})
}
function plan(name,mod,ok=false) {
    const data=structuredClone(sample)
    mod(data)
    fixture('OutputPlan',data,ok,name)
}
plan('two pipelines',()=>{},true)
plan('missing version',x=>delete x.version)
plan('unknown version',x=>x.version=2)
plan('extra prop',x=>x.targets[0].handle=93)
plan('nested extra',x=>x.pipelines[1].views[0].camera.typo=0)
plan('non-identifier',x=>x.pipelines[1].views[0].camera['lens[3].fov\n"']=0)
plan('long unknown',x=>x.pipelines[1].views[0].camera['视'.repeat(4096)]=0)
plan('null optional',x=>x.targets[0].samples=null)
plan('truncated view',x=>delete x.pipelines[0].views[0].source)
plan('normal index',x=>x.bindings[0].targetLayer=0,true)
plan('negative index',x=>x.bindings[0].targetLayer=-1)
plan('big index',x=>x.bindings[0].targetLayer=2**32)
plan('fractional index',x=>x.bindings[0].targetLayer=.9)
plan('enum case',x=>x.pipelines[0].grouping='Strict')
plan('fractional view count',x=>x.targets[0].layers=1.5)
plan('boolean for number',x=>x.targets[0].layers=true)
plan('zero views',x=>x.pipelines[1].views=[])
plan('too many pipelines',x=>x.pipelines=Array(65).fill(x.pipelines[1]))
plan('array contains number',x=>x.pipelines[0].groups[0].views=['L',1])
plan('too long',x=>x.targets[0].name='视'.repeat(97))
plan('unicode characters',x=>x.targets[0].name='𝔼'.repeat(96),true)
plan('unicode length',x=>x.targets[0].name='𝔼'.repeat(97))
plan('empty name',x=>x.targets[0].name='')
plan('max samples',x=>x.targets[0].samples=64,true)
plan('too many samples',x=>x.targets[0].samples=65)
plan('bad projection',x=>x.pipelines[1].views[0].camera.fov=125.000001)
plan('zero IPD',x=>x.pipelines[1].views[0].camera.ipd=0,true)
plan('truncated vector',x=>x.pipelines[1].views[0].camera.pivot=[1,2])
plan('out of range vector',x=>x.pipelines[1].views[0].camera.pivot=[1,2,-1000.001])
plan('fractional Hz',x=>x.pipelines[1].schedule={clock:'fixed',snapshot:'latest',frequencyHz:29.97},true)
plan('low Hz',x=>x.pipelines[1].schedule={clock:'fixed',snapshot:'latest',frequencyHz:.001})
const rig={
    asset:'actors/avatar.glb',handDetail:'closeup',
    locomotion:{root:[{t:0,pelvis:[0,1,0],ease:'cubic'}],right:[{t:0,position:[0,0,0],plant:true}]},
    bones:[{joint:'Head',keys:[{t:0,value:[0,0,0,1]}]}],
    fingers:[{target:'left.index',keys:[{t:.1,value:.2}]}]
}
const role={name:'visitor',skeleton:rig,duration:1,tracks:[
    {target:'actor.rightWeight',keys:[{t:0,value:.125,ease:'smooth'}]},
    {target:'actor.feet',keys:[{t:1,value:[0,1,0],ease:'inQuad'}]},
    {target:'actor.trackEyes',keys:[{t:.5,value:false,ease:'step'}]},
    {target:'actor.rightRotation',keys:[{t:.75,value:[0,0,0,1],ease:'outQuad'}]}
]}
function cast(name,mutate,ok=false){
    const input=structuredClone({version:1,roles:[role],attention:[{
        from:'$lead',to:'visitor',point:'eyes',offset:[0,0,0],start:0,end:1,weight:1,fadeIn:.1,fadeOut:0
    }],direction:{
        reaches:[{actor:'visitor',hand:'left',target:{body:'desk'},start:0,end:1,surface:{gap:0}}],
        framing:[{start:0,end:1,pivot:{actor:'visitor',point:'rightWrist',space:'palm'}}]
    }})
    mutate(input)
    fixture('CastInput',input,ok,name)
}
fixture('SkeletonInput',rig,true,'rig defaults')
for(const track of role.tracks)fixture('PropertyTrackInput',track,true,'key type '+track.target)
cast('ensemble defaults',()=>{},true)
cast('unknown performer property',x=>x.roles[0].aux=1)
cast('bad role name',x=>x.roles[0].name='$lead')
cast('actor time minimum',x=>x.roles[0].time=[{at:0,animation:.1}])
cast('invalid foot boolean',x=>x.roles[0].skeleton.locomotion.right[0].plant=1)
cast('invalid root value',x=>x.roles[0].skeleton.locomotion.root[0].pelvis[2]=1000.000001)
cast('invalid joint easing',x=>x.roles[0].skeleton.bones[0].keys[0].ease='bezier')
for(const [name,invalid] of [['late tuple bounds',1e12+1],['late tuple type',false]]){
    cast(name,x=>{
        const copy=structuredClone(x.roles[0])
        copy.name='second'
        x.roles.push(copy)
        const bone=structuredClone(copy.skeleton.bones[0])
        bone.joint='Neck'
        copy.skeleton.bones.push(bone)
        bone.keys=Array.from({length:17},(_,i)=>({t:i/32,value:[0,0,0,1]}))
        bone.keys[16].value[3]=invalid
    })
}
cast('digit joint easing',x=>x.roles[0].skeleton.fingers[0].keys[0].ease='cubic')
cast('unknown landmark',x=>x.attention[0].point='face')
cast('bad surface gap',x=>x.direction.reaches[0].surface.gap=-.00001)
cast('bad pivot space',x=>x.direction.framing[0].pivot.space='camera')
cast('bad key size',x=>x.roles[0].tracks[1].keys[0].value=[0,1])
cast('bad key component',x=>x.roles[0].tracks[3].keys[0].value[2]=false)
cast('unknown key type',x=>x.roles[0].tracks[2].keys[0].value='false')

const transport={
    time:[{at:0,animation:0},{at:1,animation:.5}],
    replay:[{at:0,grip:false,position:[1,2,3]}],
    left:{ownership:[{owner:'replay',at:0,until:1}],replay:[{at:0,grip:false,position:[1,2,3]}]},
    pulses:[{hand:'right',amplitude:.25,seconds:.01,on:'grab'}],
    support:{reaction:{drives:['a','b']},loads:[{at:1,point:[0,2,0],impulse:[3,4,5]}]},
    shutter:{openSeconds:-.03,closeSeconds:.01,samples:3,curve:[1,5,2]},
    sensor:{seed:4294967295,iso:102400,response:[1,0,0,0,1,0,0,0,1]}
}
function timeline(name,mod,ok=false){
    const data=structuredClone(transport)
    mod(data)
    fixture('SequenceInput',data,ok,name)
}
timeline('scene sequence',()=>{},true)
timeline('scalar alternatives',x=>{x.support.reaction='handDrive';x.shutter.curve='triangle'},true)
timeline('short reaction list',x=>x.support.reaction.drives=[])
timeline('bad reaction',x=>x.support.reaction='delayed')
timeline('wrong reaction shape',x=>x.support.reaction=3)
timeline('bad curve shape',x=>x.shutter.curve=false)
timeline('bad nested weight',x=>x.shutter.curve[1]=-1)
timeline('negative impulse overflow',x=>x.support.loads[0].impulse[0]=-10001)
timeline('invalid recorded clock',x=>x.left.replay[0].recordedAt=-1)
timeline('bad hand',x=>x.pulses[0].hand='other')
timeline('invalid response',x=>x.sensor.response[7]=-1)
timeline('bad seed',x=>x.sensor.seed=4294967296)
timeline('unknown transport field',x=>x.other=0)
timeline('bad transport version',x=>x.version=2)
const set={
    version:1,
    physics:{hand:{at:[0,1,0],radius:.03,pressure:{}},prop:{at:[1,0,0],radius:.08,color:[0,1,64]}},
    instances:[
        {kind:'mesh',vertices:[[0,0,0],[0,1,0],[1,0,0]],indices:[0,1,2]},
        {kind:'sphere',radii:[1,2,3],sides:3},
        {kind:'box',size:[1,1,1]},
        {kind:'tube',end:[1,0,0],radii:[.2,.5],sides:128,caps:true}
    ].map((geometry,i)=>({name:'p'+i,geometry,center:[0,0,0],paint:{finish:'leaf',rgb:[1,2,3],roughness:.5}})),
    forces:[{body:'$prop',id:0,start:0,end:1,force:[-100000,0,100000]}],
    drives:[{body:'$prop',id:0,start:0,end:1,keys:[{t:0,position:[1,2,3]}]}]
}
function world(name,mod,ok=false) {
    const data=structuredClone(set)
    mod(data)
    fixture('WorldInput',data,ok,name)
}
world('scene defaults',()=>{},true)
world('component endpoint',x=>x.instances[0].geometry.vertices[1][2]=-1000,true)
world('precision at minimum',x=>{x.instances[2].geometry.size[0]=.00001;x.instances[2].paint.roughness=.02},true)
world('component range',x=>x.instances[0].geometry.vertices[1][2]=-1000.00001)
world('component type',x=>x.instances[0].geometry.vertices[0][0]=null)
world('component length',x=>x.instances[0].geometry.vertices[2]=[0,1])
world('float index',x=>x.instances[0].geometry.indices[2]=.25)
world('shape discriminator',x=>x.instances[0].geometry.kind='cone')
world('foreign shape property',x=>x.instances[2].geometry.sides=4)
world('too few sides',x=>x.instances[1].geometry.sides=2)
world('too many sides',x=>x.instances[3].geometry.sides=129)
world('missing paint',x=>delete x.instances[0].paint)
world('unknown finish',x=>x.instances[3].paint.finish='spark')
world('unknown drive clock',x=>x.drives[0].clock='display')
world('empty drive',x=>x.drives[0].keys=[])
world('bad drive rotation',x=>x.drives[0].keys[0].rotation=[1,2,3,4])
world('bad preload',x=>x.physics.hand.pressure.preload=.00221)
world('bad prop color',x=>x.physics.prop.color[1]=64.000001)
world('bad force',x=>x.forces[0].force[1]=-100001)
world('bad light',x=>x.lights={focus:[0,1,0],halfWidth:2,points:[{at:[0,1,0],power:1,rgb:[1,1,1],radius:0}]})
const ir=JSON.parse(fs.readFileSync(new URL('../../authoring/studio.ir.json',import.meta.url)))
fixture('Output',ir.output,true,'output')
for(const [k,v] of [['bits',15],['gain',[1,0,1]],['cfa','RGGBx'],['dng',1],['blackLevel',-1],['readNoise',257]])
    fixture('Output',{...ir.output,[k]:v},false,k)
fixture('HandKey',ir.timeline[0],true,'hand')
for(const owner of ['auto','timeline','replay','desktop','controller','unavailable'])
    fixture('Lease',{at:0,until:3600,owner},true,'owner '+owner)
for(const [owner,at,until] of [['bot',0,1],[null,0,1],['replay',-1,1],['auto',0,3600.01]])
    fixture('Lease',{owner,at,until},false,'invalid lease '+String(owner))
for(const [action,value,accept] of [
    ['pulse',0,true],['pulse',2,true],['pulse',2.00000001,false],
    ['style',0,true],['style',3,true],['style',1.5,false],['style',4,false],
    ['capture',1,true],['capture',0,false],['capture',true,false],
    ['exposure',-4,true],['exposure',4.00000001,false],['exposure','4',false],
    ['callback',1,false],[null,1,false]
])fixture('Reaction',{event:'grab',action,value},accept,action+' '+value)
fixture('Reaction',{event:'bad',action:'capture',value:1},false,'unknown event')
fixture('Reaction',{event:'grab',action:'capture',value:1,extra:0},false,'unknown event property')
fixture('Reaction',{event:'grab',value:1},false,'missing discriminator')
fixture('HandKey',{...ir.timeline[0],grip:0},false,'grip')
fixture('HandKey',{...ir.timeline[0],position:[0,true,1]},false,'non numeric pose')
fixture('ContractVersion',{major:1,minor:0},true,'version')
const startup={major:1,minor:0,startup:1}
fixture('ContractVersion',startup,false,'older contract rejects startup')
fixture('StartupContract',startup,true,'startup capability')
fixture('StartupContract',{...startup,startup:2},false,'unsupported startup capability')
fixture('HostLaunch',{},true,'sparse launch')
fixture('HostLaunch',{device:{api:14,adapter:0,headless:true},tasks:{workers:0,prewarm:false},
    playback:{loop:false,frames:10},clock:{displayHz:90,startSeconds:0},
    scene:{size:{width:64,height:8192},ipd:0,samples:4},capture:{disabled:true,every:1},
    diagnostics:{profile:true,metrics:'first.csv'},input:{ipc:'studio.test'}},true,'explicit launch defaults')
fixture('HostLaunch',{tasks:{budgetUs:100},events:{sources:[
    {name:'meter',frequencyHz:.001},{name:'shutter',frames:[0,120,240]}]}},true,'renderer launch')
for(const [input,why] of [
    [{device:{api:'14'}},'text API'],[{device:{window:{width:320,height:20}}},'small window'],
    [{tasks:{workers:33}},'launch workers'],[{tasks:{budgetUs:0}},'zero budget'],
    [{scene:{samples:3}},'bad samples'],[{input:{ipc:''}},'empty launch IPC'],
    [{events:{sources:[{name:'photo',frames:[0,-1]}]}},'launch frame index'],
    [{events:{sources:[{name:'photo',frequencyHz:481}]}},'launch event rate'],
    [{'--frames':5},'raw CLI project']
])fixture('HostLaunch',input,false,why)
fixture('RuntimePlan',{base:{clock:{physicsHz:30,displayHz:480,startSeconds:0}}},true,'clock limits')
fixture('RuntimePlan',{base:{clock:{physicsHz:480,displayHz:1,startSeconds:3600}}},true,'clock limits reversed')
fixture('RuntimePlan',{base:{clock:{startSeconds:false}}},false,'bad start')
fixture('RuntimePlan',{base:{clock:{endSeconds:0}}},true,'unbounded end')
fixture('RuntimePlan',{base:{clock:{endSeconds:3600}}},true,'last valid end')
fixture('RuntimePlan',{base:{clock:{endSeconds:-.0001}}},false,'negative end')
fixture('RuntimePlan',{base:{clock:{endSeconds:3600.01}}},false,'end past limit')
for(const simulation of ['auto','fixed','realtime'])
    fixture('RuntimePlan',{base:{simulation}},true,'simulation '+simulation)
fixture('RuntimePlan',{defaultPreset:'selected',presets:[{name:'selected',settings:{simulation:'unknown'}}]},
    false,'unknown simulation')
fixture('RuntimePlan',{presets:[{name:'b',settings:{clock:{physicsHz:29}}}]},false,'invalid preset')
const packet={entity:[0,4294967295],words:Array.from({length:16},(_,i)=>i)}
const send={version:1,id:6,op:'send',epoch:2,ttlMs:100,port:4,value:packet}
fixture('RuntimeCommand',send,true,'addressed binary control')
fixture('RuntimeCommand',{...send,port:0},false,'port is one based')
fixture('RuntimeCommand',{...send,value:{...packet,words:packet.words.slice(1)}},false,'short message')
fixture('RuntimeCommand',{...send,value:{...packet,entity:[1]}},false,'truncated entity')
const channel={port:3,name:'measure.raw_1',format:'state-A.42',kind:'component',stride:64,
               capacity:8,readable:true,writable:false,count:1,sequence:4,timeUs:99,row:0,value:packet}
const inspect=(patch,ok,label)=>fixture('RuntimeReply',{version:1,id:3,result:'snapshot',clockUs:9,
    port:{...channel,...patch}},ok,label)
inspect({},true,'component reply')
inspect({name:'x'.repeat(64)},true,'longest inline label')
inspect({name:'x'.repeat(65)},false,'oversized inline label')
inspect({format:'ab/cd'},false,'illegal inline label')
inspect({format:'状态'},false,'non-ASCII wire id')
inspect({name:'bad'+String.fromCharCode(0)+'name'},false,'embedded nul')
const shared={capacityBytes:256,allocationBytes:4294967296,memoryTypeIndex:31,
              deviceUUID:[1,2,3,4294967295],driverUUID:[0,0,0,4]}
fixture('SharedBufferInfo',shared,true,'shared buffer identity')
fixture('SharedBufferInfo',{...shared,memoryTypeIndex:32},false,'unknown memory type')
fixture('SharedBufferInfo',{...shared,capacityBytes:0},false,'empty shared buffer')
fixture('SharedBufferInfo',{...shared,driverUUID:[1,2,3]},false,'short driver identity')
fixture('SharedBufferInfo',{...shared,allocationBytes:2**53},false,'inexact allocation length')
fixture('SharedBufferInfo',{...shared,memory:123},false,'OS handles in serialized data')
fixture('ContractVersion',{major:2,minor:0},false,'major version')
fixture('ProgramFormat',{format:'stereo-studio',version:1},true,'format')
fixture('ProgramFormat',{format:'stereo-studio',version:0},false,'format version')
const runtime={...ir,contract:{major:1,minor:0},outputs:sample,
    tracks:[{target:'camera.fov',keys:[{t:0,value:42,ease:'step'}]}]}
delete runtime.views
tests.push({type:'IR',data:runtime,ok:true,reason:'program'})
const published={...runtime,shading:{version:1,module:'a'.repeat(64),
    params:[{name:'gain',width:1,keys:[{t:0,value:[1],ease:'linear'}]}],
    filters:{edge:{name:'edge',inputs:['linear','field'],output:'mask',divisor:2}}}}
fixture('StudioDocument',published,true,'complete published scene')
function sceneCase(reason,edit){
    const spec=structuredClone(published)
    edit(spec)
    fixture('StudioDocument',spec,false,reason)
}
sceneCase('top field',d=>d.unknown=1)
sceneCase('unpublished source',d=>d.shading.programs={})
sceneCase('module alphabet',d=>d.shading.module='Q'.repeat(64))
sceneCase('short module',d=>d.shading.module='ab')
sceneCase('foreign uniform property',d=>d.shading.params[0].legacy=true)
sceneCase('bad uniform width',d=>d.shading.params[0].width=5)
sceneCase('bad shader time',d=>d.shading.params[0].keys[0].t=-1)
sceneCase('oversized uniform',d=>d.shading.params[0].keys[0].value[0]=1e6+1)
sceneCase('invalid filter input',d=>d.shading.filters.edge.inputs[0]='red')
sceneCase('invalid filter divisor',d=>d.shading.filters.edge.divisor=3)
sceneCase('undocumented filter field',d=>d.shading.filters.edge.expression='internal')
sceneCase('invalid samples',d=>d.samples=3)
sceneCase('invalid feature',d=>d.contract.presentation=2)
sceneCase('wrong view count',d=>d.views=['left'])
sceneCase('invalid fallback view',d=>d.views=['left',0])
sceneCase('long filter name',d=>d.shading.filters['f'.repeat(49)]=d.shading.filters.edge)
sceneCase('too many filters',d=>{
    for(let i=0;i<16;i++)d.shading.filters['f'+i]=d.shading.filters.edge
})
const proc=spawnSync(process.argv[2],['--cross'],{input:tests.map(t=>JSON.stringify(t)).join('\n')+'\n',
    encoding:'utf8',windowsHide:true,timeout:20000})
if(proc.error)throw proc.error
assert.equal(proc.status,0,proc.stderr)
const replies=proc.stdout.trimEnd().split(/\r?\n/).map(s=>JSON.parse(s))
assert.equal(tests.length,replies.length)
const paths=new Map([
    ['top field','unknown'],
    ['unpublished source','shading.programs'],
    ['module alphabet','shading.module'],
    ['short module','shading.module'],
    ['foreign uniform property','shading.params[0].legacy'],
    ['bad uniform width','shading.params[0].width'],
    ['bad shader time','shading.params[0].keys[0].t'],
    ['oversized uniform','shading.params[0].keys[0].value[0]'],
    ['invalid filter input','shading.filters.edge.inputs[0]'],
    ['invalid filter divisor','shading.filters.edge.divisor'],
    ['undocumented filter field','shading.filters.edge.expression'],
    ['invalid samples','samples'],
    ['invalid feature','contract.presentation'],
    ['wrong view count','views'],
    ['invalid fallback view','views[1]'],
    ['unknown performer property','roles[0].aux'],
    ['bad role name','roles[0].name'],
    ['actor time minimum','roles[0].time'],
    ['invalid foot boolean','roles[0].skeleton.locomotion.right[0].plant'],
    ['invalid root value','roles[0].skeleton.locomotion.root[0].pelvis[2]'],
    ['invalid joint easing','roles[0].skeleton.bones[0].keys[0].ease'],
    ['late tuple bounds','roles[1].skeleton.bones[1].keys[16].value[3]'],
    ['late tuple type','roles[1].skeleton.bones[1].keys[16].value[3]'],
    ['digit joint easing','roles[0].skeleton.fingers[0].keys[0].ease'],
    ['unknown landmark','attention[0].point'],
    ['bad surface gap','direction.reaches[0].surface.gap'],
    ['bad pivot space','direction.framing[0].pivot.space'],
    ['bad key size','roles[0].tracks[1].keys[0].value'],
    ['bad key component','roles[0].tracks[3].keys[0].value[2]'],
    ['unknown key type','roles[0].tracks[2].keys[0].value'],
    ['short reaction list','support.reaction.drives'],
    ['bad nested weight','shutter.curve[1]'],
    ['bad reaction','support.reaction'],
    ['negative impulse overflow','support.loads[0].impulse[0]'],
    ['invalid recorded clock','left.replay[0].recordedAt'],
    ['invalid response','sensor.response[7]'],
    ['component range','instances[0].geometry.vertices[1][2]'],
    ['component type','instances[0].geometry.vertices[0][0]'],
    ['component length','instances[0].geometry.vertices[2]'],
    ['shape discriminator','instances[0].geometry.kind'],
    ['foreign shape property','instances[2].geometry.sides'],
    ['unknown drive clock','drives[0].clock'],
    ['bad drive rotation','drives[0].keys[0].rotation[1]'],
    ['bad preload','physics.hand.pressure.preload'],
    ['bad force','forces[0].force[1]'],
    ['bad light','lights.points[0].radius'],
    ['extra prop','targets[0].handle'],
    ['nested extra','pipelines[1].views[0].camera.typo'],
    ['non-identifier','pipelines[1].views[0].camera["lens[3].fov\\n\\""]'],
    ['truncated view','pipelines[0].views[0].source'],
    ['missing version','version'],
    ['launch workers','tasks.workers'],
    ['launch frame index','events.sources[0].frames[1]'],
    ['launch event rate','events.sources[0].frequencyHz'],
    ['invalid preset','presets[0].settings.clock.physicsHz'],
    ['unknown simulation','presets[0].settings.simulation'],
    ['unknown version','version'],
    ['null optional','targets[0].samples'],
    ['enum case','pipelines[0].grouping'],
    ['negative index','bindings[0].targetLayer'],
    ['array contains number','pipelines[0].groups[0].views[1]'],
    ['out of range vector','pipelines[1].views[0].camera.pivot[2]'],
    ['bad projection','pipelines[1].views[0].camera.fov'],
    ['truncated vector','pipelines[1].views[0].camera.pivot'],
    ['missing discriminator','action'],
    ['unknown event','event'],
    ['unknown event property','extra'],
    ['non numeric pose','position[1]']
])
const seen=new Set()
for(const [i,r] of replies.entries()){
    const t=tests[i]
    assert.equal(r.ok,t.ok,t.reason+' '+r.message)
    if(paths.has(t.reason)){
        assert.equal(r.ok,false,t.reason)
        assert(r.message.endsWith(' at '+paths.get(t.reason)),t.reason+' path '+r.message)
        assert(!r.message.includes('\n'))
        seen.add(t.reason)
    }
    if(t.reason==='long unknown')
        assert(r.message.length<512&&r.message.endsWith('...]'),r.message)
    if(!r.ok||t.type==='IR')continue
    if(t.reason==='ensemble defaults'){
        assert.deepEqual(r.data.roles[0].tracks,role.tracks)
        assert.equal(r.data.roles[0].skeleton.bones[0].keys[0].ease,'smooth')
        assert.equal(r.data.roles[0].skeleton.locomotion.right[0].plant,true)
        assert.equal(r.data.direction.reaches[0].surface.gap,0)
        assert.equal(r.data.direction.reaches[0].target.space,'world')
    }
    if(t.reason==='scene defaults'){
        assert.equal(r.data.instances[1].visible,true)
        assert.equal(r.data.physics.prop.finish,'matte')
        assert.equal(r.data.drives[0].clock,'physics')
        assert.equal(r.data.drives[0].maxForce,20)
        assert.equal(r.data.drives[0].keys[0].ease,'smooth')
        assert.deepEqual(r.data.instances[0].geometry,set.instances[0].geometry)
    }
    assert.equal(check['check'+t.type](r.data),true,t.reason+' round-trip')
}
assert.deepEqual([...seen].sort(),[...paths.keys()].sort())
assert.equal(replies[0].data.bindings[0].targetLayer,0)
assert.equal(replies[0].data.targets[0].samples,1)
assert.equal(replies[0].data.pipelines[1].views[0].camera.fov,52)
assert(Math.abs(replies[0].data.pipelines[1].views[0].camera.ipd-.064)<1e-7)
assert.equal(replies[0].data.pipelines[0].views[0].sourceIndex,0)
const resultOf=name=>replies[tests.findIndex(t=>t.reason===name)].data
assert.deepEqual(resultOf('program'),{fov:42,tracks:1,outputs:2})
assert.deepEqual(resultOf('complete published scene').shading,published.shading)
console.log(tests.length,'cross-process record tests passed')
