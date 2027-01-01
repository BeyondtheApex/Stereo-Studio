import assert from 'node:assert/strict'
import fs from 'node:fs'
import path from 'node:path'
import { createRequire } from 'node:module'
import {environment,emitSchema,work,directory} from '../../contracts/environment.mjs'
import {project,compatibility,verifyCompatibility} from '../../contracts/model.mjs'
import {generate} from '../../contracts/build.mjs'
import {native} from '../../contracts/native.mjs'
import {wire} from '../../contracts/wire.mjs'
import {clockSettings} from '../../contracts/clock.mjs'

const env=environment()
const raw=await emitSchema(env), model=project(raw,env)
const expected=JSON.parse(fs.readFileSync(path.join(directory,'releases/1.0.json'),'utf8'))
function verify(current,previous=expected){
    verifyCompatibility(previous,compatibility(current,previous.version))
}
verify(model)
// Native code consumes a fixed-sized projection. A changed bound or enum
// order must invalidate the module data id, even if sizeof stays identical.
{
    const id=m=>native(m)['src/contracts/generated/Native.h'].match(/STUDIO_DATA_ID .*0x(\w+)\)/)[1]
    const defs=structuredClone(model.defs)
    defs.Coordinate.maximum-=1
    assert.notEqual(id(model),id({...model,defs}))
    assert.match(native({...model,defs})['src/contracts/generated/Native.hpp'],/x<=999.0f/)
    const enums=structuredClone(model.enums)
    enums.Owner=Object.fromEntries(Object.entries(enums.Owner).reverse())
    assert.notEqual(id(model),id({...model,enums}))
    defs.Position.maxItems=4
    assert.throws(()=>native({...model,defs}),/fixed native array/)
    const models=structuredClone(model.models)
    models.RuntimePose.position='string'
    assert.throws(()=>native({...model,models}),/No fixed-size ABI record/)
}
for(const invalid of [{fallback:0},{field:'fps'},{option:'fps'},{unit:'ms/*'},{scope:'all'}]){
    const defs=structuredClone(model.defs)
    Object.assign(defs.ClockRequest.properties.physicsHz['x-launch'],invalid)
    assert.throws(()=>clockSettings({...model,defs}),/ClockRequest[.]/)
}
{
    const defs=structuredClone(model.defs)
    const feature=defs.RuntimeSettings.properties.simulation['x-launch']
    feature.fallback='realtime'
    assert.match(clockSettings({...model,defs})['src/contracts/generated/ClockValues.hpp'],
        /defaultSimulation=wire::SimulationMode::Realtime/)
    feature.fallback='background'
    assert.throws(()=>clockSettings({...model,defs}),/RuntimeSettings[.]simulation/)
}
for(const [invalid,message] of [
    [{option:'program'},/Invalid or repeated --program/],
    [{option:'device'},/Invalid or repeated --device/],
    [{scope:'kernel'},/invalid launch scope/],
    [{fallback:33},/bad default/],
    [{shortName:'-j'},/unexpected launch annotation/]
]){
    const defs=structuredClone(model.defs)
    Object.assign(defs.LaunchTasks.properties.workers['x-launch'],invalid)
    assert.throws(()=>clockSettings({...model,defs}),message)
}
{
    const defs=structuredClone(model.defs)
    defs.LaunchDevice.properties.window['x-launch'].fallback='64x360'
    const header=clockSettings({...model,defs})['src/contracts/generated/ClockValues.hpp']
    assert.match(header,/deviceWindowWidth=64, deviceWindowHeight=360/)
    defs.LaunchDevice.properties.window['x-launch'].fallback='63x360'
    assert.throws(()=>clockSettings({...model,defs}),/invalid initial extent/)
}
const clip=model.check('ClipLayerInput')
for(const value of ['2',2,0,4294967295])assert.equal(clip({clip:value,start:0,end:1}),true)
for(const value of [null,'',true,-1,2.4,4294967296,{},[]])assert.equal(clip({clip:value,start:0,end:1}),false)
// Reject unsupported branch constraints instead of accidentally dropping them.
{
    const defs=structuredClone(model.defs)
    defs.RigSymbol.pattern='[A-Z]+'
    assert.throws(()=>wire({...model,defs}),/unsupported union constraint/)
}
{
    const models=structuredClone(model.models)
    models.ClipLayerInput.clip.union=['string','float32']
    assert.throws(()=>wire({...model,models}),/Unsupported wire union/)
}
const source=model.check('MotionSourceInput')
for(const id of ['A','z-9_', 'x'.repeat(64)])assert(source({id,asset:'rig.glb',joints:{a:'b'}}))
for(const id of ['a\n','x!',':','', 'x'.repeat(65)])assert(!source({id,asset:'rig.glb'}))
for(const joints of [[],null,{},{a:''},{'':'b'},{a:0}])assert(!source({id:'A',asset:'rig.glb',joints}))
{
    const defs=structuredClone(model.defs)
    defs.MotionAlias.pattern='^\\w+$'
    assert.throws(()=>wire({...model,defs}),/unsupported text pattern/)
}
{
    const defs=structuredClone(model.defs)
    defs.JointMap.propertyNames.pattern='.+'
    assert.throws(()=>wire({...model,defs}),/unsupported dictionary constraint/)
}
{
    const models=structuredClone(model.models)
    models.MotionSourceInput.joints.record='uint32'
    assert.throws(()=>wire({...model,models}),/MotionSourceInput.joints unsupported dictionary entry/)
}
{
    const models=structuredClone(model.models)
    models.StageInput.filters.record='RuntimePlan'
    assert.throws(()=>wire({...model,models}),/StageInput.filters unsupported dictionary entry/)
}
{
    const defs=structuredClone(model.defs)
    defs.FilterTable.additionalProperties.minProperties=2
    assert.throws(()=>wire({...model,defs}),/unsupported dictionary value constraint/)
}
function reject(change,pattern){
    const next=structuredClone(raw)
    change(next.bundle.$defs,next)
    assert.throws(()=>verify(project(next,env)),pattern)
}
reject(d=>d.Camera.properties.yaw['x-field'].id=1001,/Duplicate property ID/)
reject(d=>d.Camera.properties.fov['x-field'].id=99123,/Incompatible fields 1005/)
reject(d=>d.Camera.properties.fov.default=0,/invalid default/)
reject(d=>d.Camera.properties.fov.default=35,/Incompatible fields 1005/)
reject(d=>d.Camera.properties.fov.minimum=9,/Incompatible fields 1005/)
reject(d=>delete d.Camera.properties.convergence,/Incompatible fields 1007/)
reject(d=>d.Actor.properties.reachSoftness.default=-.00001,/invalid default/)
reject(d=>d.Style.properties.grain.default=-.00001,/invalid default/)
reject(d=>delete d.Actor.properties.feet['x-field'],/explicit stable ID/)
reject(d=>d.Light.properties.color['x-field'].member='key',/Aliased property/)
reject(d=>d.LogicalView.properties.name.maxLength=97,/Incompatible records LogicalView/)
reject((d,r)=>{
    const e=r.enums.ViewGrouping
    r.enums.ViewGrouping={Disabled:e.Disabled,Auto:e.Auto,Strict:e.Strict}
    d.ViewGrouping.enum=Object.values(r.enums.ViewGrouping)
},/Incompatible enums ViewGrouping/)
// Only model additions with an explicit old release and missing-value
// semantics may project back to a previously certified record.
const after={major:1,minor:0}
function extra(d) {
    d.RenderPipeline.properties.trialLimit={type:'integer',minimum:1,maximum:32,'x-added-after':after}
}
reject(d=>{extra(d);delete d.RenderPipeline.properties.trialLimit['x-added-after']},/Incompatible records RenderPipeline/)
reject(d=>{extra(d);d.RenderPipeline.required.push('trialLimit')},/optional without a default/)
reject(d=>{extra(d);d.RenderPipeline.properties.trialLimit.default=1},/optional without a default/)
reject(d=>{extra(d);d.RenderPipeline.properties.trialLimit['x-added-after']={major:1,minor:1}},/addition version/)
reject(d=>{extra(d);d.RenderPipeline.properties.width.minimum=2},/Incompatible records RenderPipeline/)
reject(d=>{extra(d);delete d.RenderPipeline.properties.after},/Incompatible records RenderPipeline/)
reject(d=>{d.RenderPipeline.properties.after['x-added-after']=after},/Incompatible records RenderPipeline/)
const extended=structuredClone(raw)
extra(extended.bundle.$defs)
const expanded=project(extended,env)
verify(expanded)
const next={...expanded,version:{major:1,minor:1}}
const released=compatibility(next)
assert.notEqual(released.records.RenderPipeline,expected.records.RenderPipeline)
verify(next,released)
verify(next)
assert.throws(()=>verify({...model,version:next.version},released),/Incompatible records RenderPipeline/)
reject(d=>d.PulseAction.required=d.PulseAction.required.filter(k=>k!=='action'),/discriminator coverage/)
reject(d=>d.PulseAction.properties.action.const='style',/discriminator literal/)
assert.equal(model.check('Unit')(.008),true)
assert.equal(model.check('Unit')(-.008),false)
assert.equal(model.check('Actor')({reachSoftness:.08}),true)
assert.equal(model.check('Actor')({reachSoftness:.0800001}),false)
assert.equal(model.check('Actor')({reachSoftness:-.0000001}),false)
assert.equal(model.check('Style')({grain:.008}),true)
assert.equal(model.check('Camera')({ipd:.064}),true)

const tmp=fs.mkdtempSync(path.join(work,'test-extension-'))
try{
    for(const file of fs.readdirSync(directory).filter(f=>f.endsWith('.tsp')))
        fs.copyFileSync(path.join(directory,file),path.join(tmp,file))
    const name=path.join(tmp,'properties.tsp')
    // A field is added in one place without modifying either emitter or SDK.
    const input=fs.readFileSync(name,'utf8')
    fs.writeFileSync(name,input.replace('model Camera {','model Camera {\n'+
        '  @extension("x-field", #{id:1099,unit:"m"}) @minValue(0) @maxValue(10) testOffset?: float32 = 0.5;'))
    // A new native field must participate in reload comparisons without a
    // hand-maintained list of structural members.
    const compute=path.join(tmp,'compute.tsp')
    fs.writeFileSync(compute,fs.readFileSync(compute,'utf8')
        .replace('model ComputePlan {','model ComputePlan { futurePlan?: uint32;')
        .replace('model ComputeKernel {','model ComputeKernel { futureKernel?: uint32;'))
    const pipelines=path.join(tmp,'pipelines.tsp')
    fs.writeFileSync(pipelines,fs.readFileSync(pipelines,'utf8')
        .replace('model RenderPipeline {','model RenderPipeline {\n'+
            '  @extension("x-added-after", #{major:1,minor:0}) trialBudget?: uint32;'))
    const startup=path.join(tmp,'startup.tsp')
    fs.writeFileSync(startup,fs.readFileSync(startup,'utf8').replace('model ClockRequest {','model ClockRequest {\n'+
        '  @extension("x-launch", #{field:"trialHz", option:"trial-hz", fallback:24, unit:"Hz"}) '+
        '@minValue(2) @maxValue(100) trialFrequency?: float64;'))
    const studio=path.join(tmp,'studio.tsp')
    fs.writeFileSync(studio,fs.readFileSync(studio,'utf8').replace('model FilterInput {',
        'model FilterInput { @maxValue(8) trialRadius?: uint32;'))
    const changed=project(await emitSchema(env,tmp),env)
    verify(changed)
    assert.equal(changed.fields.length,model.fields.length+1)
    const files=await generate(changed,env)
    const find=n=>Object.entries(files).find(([file])=>file.endsWith('/'+n))[1]
    assert.match(find('Outputs.hpp'),/sameExceptNodes\([^{}]+\{[^{}]*this->trialBudget==other.trialBudget/)
    assert.match(find('Outputs.hpp'),/sameExceptSteps\([^{}]+\{[^{}]*this->futurePlan==other.futurePlan/)
    assert.match(find('Outputs.hpp'),/sameExceptParams\([^{}]+\{[^{}]*this->futureKernel==other.futureKernel/)
    assert.match(find('Fields.hpp'),/float testOffset\{0.5f\}/)
    assert.match(find('OutputsJson.cpp'),/r\.field\("testOffset", x\.testOffset, false, \{0, 10\}\)/)
    assert.match(find('Bindings.hpp'),/out\.scene\.camera\.testOffset=v\.x/)
    assert.match(find('Camera.hpp'),/out\.testOffset=in\.testOffset/)
    assert.match(find('Properties.hpp'),/CameraTestOffset=1099/)
    assert.match(find('wire.ts'),/trialBudget\?: number/)
    assert.match(find('Outputs.hpp'),/std::optional<std::uint32_t> trialBudget/)
    assert.match(find('OutputsJson.cpp'),/r\.field\("trialBudget", x\.trialBudget, false[,)]/)
    assert.match(find('properties.ts'),/"camera\.testOffset":\{"id":1099/)
    assert.match(find('wire.ts'),/testOffset\?: number/)
    assert.match(find('wire.ts'),/trialFrequency\?: number/)
    assert.match(find('properties.ts'),/runtimeDefaults=.*"trialFrequency":24/)
    assert.match(find('properties.ts'),/runtimeClockInfo=.*"trialFrequency":\{"minimum":2,"maximum":100,"unit":"Hz","option":"--trial-hz"\}/)
    assert.match(find('ClockValues.hpp'),/double trialHz=24/)
    assert.match(find('ClockValues.hpp'),/ClockTrialFrequency, "clock.trialFrequency", "--trial-hz"/)
    assert.match(find('properties.ts'),/launchInfo=.*"name":"clock.trialFrequency","flag":"--trial-hz"/)
    assert.match(find('ClockValues.hpp'),/visit\("trialFrequency", "--trial-hz", "Hz", 2, 100, &ClockValues::trialHz, &wire::ClockRequest::trialFrequency\)/)
    const validators=path.join(tmp,'checks.cjs')
    fs.writeFileSync(validators,find('checks.cjs'))
    const {checkOutputPlan,checkRuntimePlan,checkStageInput}=createRequire(import.meta.url)(validators)
    const filter={name:'edge',inputs:['linear'],output:'mask',divisor:2,trialRadius:8}
    const stage={version:1,params:[],filters:{edge:filter}}
    assert(checkStageInput(stage))
    filter.trialRadius=9
    assert(!checkStageInput(stage))
    assert.equal(checkStageInput.errors[0].instancePath,'/filters/edge/trialRadius')
    assert(checkRuntimePlan({base:{clock:{trialFrequency:42}}}))
    assert(!checkRuntimePlan({base:{clock:{trialFrequency:101}}}))
    const plan={version:1,pipelines:[{name:'aux',grouping:'auto',views:[{
        name:'observer',source:'camera',camera:{testOffset:5}}],outputs:[{name:'display',stage:'display'}]}],
        targets:[{name:'result',kind:'offscreen',format:'rgba8-unorm',color:'display-srgb',layers:1}],
        bindings:[{pipeline:'aux',output:'display',view:'observer',target:'result',conversion:'identity'}]}
    assert(checkOutputPlan(plan))
    plan.pipelines[0].views[0].camera.testOffset=10.1
    assert(!checkOutputPlan(plan))
    if(process.argv.includes('--variant')){
        const dest=path.join(work,'variant')
        for(const name of ['src/contracts/Decode.hpp','src/capture/Capture.hpp']){
            fs.mkdirSync(path.dirname(path.join(dest,name)),{recursive:true})
            fs.copyFileSync(path.join(directory,'..',name),path.join(dest,name))
        }
        for(const [name,data] of Object.entries(files)){
            const filename=path.join(dest,name)
            fs.mkdirSync(path.dirname(filename),{recursive:true})
            fs.writeFileSync(filename,data)
        }
    }
} finally {fs.rmSync(tmp,{recursive:true})}
console.log('Compatibility mutations, precise decimal bounds and single-declaration extension passed')
