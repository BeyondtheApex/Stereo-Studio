import { banner, cppFloat, expect, identifier, quote } from './model.mjs'

// A clock request stays sparse until the preset and explicit overrides are
// known. Generate the native defaults and bindings from the very same fields
// that the two wire readers validate. No per-frame reflection.
function launchFields(model) {
    const schema=model.defs.ClockRequest
    const names=new Set(), options=new Set()
    const fields=[]
    for (const [name,field] of Object.entries(schema.properties)) {
        const type=model.models.ClockRequest[name]
        const low=field.minimum,high=field.maximum
        const info=field['x-launch']
        const path='ClockRequest.'+name
        expect((type==='float32'||type==='float64')&&Number.isFinite(low)&&Number.isFinite(high)&&low<=high&&
               field.default===undefined&&!schema.required?.includes(name),path+' must be a bounded optional clock value')
        expect(info&&Object.keys(info).every(k=>['field','option','fallback','unit','scope'].includes(k))&&
               ['display','scene'].includes(info.scope??'scene')&&Number.isFinite(info.fallback)&&
               info.fallback>=low&&info.fallback<=high&&typeof info.option==='string'&&/^[a-z][a-z0-9-]*$/.test(info.option)&&
               ['Hz','s'].includes(info.unit),path+' needs a valid x-launch annotation')
        const fieldName=identifier(info.field),flag='--'+info.option
        expect(!names.has(fieldName)&&!options.has(flag),path+' duplicates a native field or option')
        names.add(fieldName)
        options.add(flag)
        fields.push({name:identifier(name),type,fieldName,flag,low,high,unit:info.unit,fallback:info.fallback})
    }
    expect(fields.length,'No clock fields')
    const settings=model.defs.RuntimeSettings,mode=settings.properties.simulation
    const info=mode['x-launch']
    const selected=Object.entries(model.enums.SimulationMode).find(([,value])=>value===info?.fallback)
    expect(selected&&Object.keys(info).length===1&&mode.default===undefined&&
           !settings.required?.includes('simulation')&&model.models.RuntimeSettings.simulation==='SimulationMode',
           'RuntimeSettings.simulation requires an optional mode and a valid fallback')
    return {fields,selected}
}

export function startupTables(model) {
    const {fields,selected}=launchFields(model)
    const clock=Object.fromEntries(fields.map(f=>[f.name,f.fallback]))
    const limits=Object.fromEntries(fields.map(f=>[f.name,{
        minimum:f.low,maximum:f.high,unit:f.unit,option:f.flag,
    }]))
    return [
        'export const runtimeDefaults='+quote({clock,simulation:selected[1]})+' as const',
        'export const runtimeClockInfo='+quote(limits)+' as const',
        'export const launchInfo='+quote(launchOptions(model))+' as const',
    ]
}

export function clockSettings(model) {
    const {fields,selected}=launchFields(model)
    const members=[],bindings=[]
    for(const {name,type,fieldName,flag,low,high,unit,fallback} of fields){
        const numeric=type==='float32'?'float':'double'
        const value=type==='float32'?cppFloat(fallback):quote(fallback)
        members.push('    '+numeric+' '+fieldName+'='+value+';')
        bindings.push('    visit('+[quote(name),quote(flag),quote(unit),low,high,
            '&ClockValues::'+fieldName,'&wire::ClockRequest::'+name].join(', ')+');')
    }
    return {'src/contracts/generated/ClockValues.hpp':banner+[
        '#pragma once',
        '#include "Outputs.hpp"',
        '#include <cstddef>',
        '#include <string_view>',
        '',
        'namespace studio::contract {',
        'inline constexpr auto defaultSimulation=wire::SimulationMode::'+identifier(selected[0])+';',
        'struct ClockValues {',
        ...members,
        '    bool operator==(const ClockValues&) const = default;',
        '};',
        'inline constexpr std::size_t clockCount='+bindings.length+';',
        'template<class F> constexpr void clockFields(F&& visit) {',
        ...bindings,
        '}',
        '} // namespace studio::contract',
        '',...launchHeader(model),
    ].join('\n')}
}

// Compile startup declarations once. Project authoring, override checking,
// native argument types and mode selection consume the same option table.
function launchOptions(m) {
    const options=[], seen=new Set(['--help','--program'])
    function add(item) {
        expect(/^--[a-z][a-z0-9-]*$/.test(item.flag)&&!seen.has(item.flag),'Invalid or repeated '+item.flag)
        seen.add(item.flag)
        options.push(item)
    }
    for(const [section,group] of Object.entries(m.models.HostLaunch)){
        if(group==='LaunchEvents')continue // Events remain structured across the host boundary.
        for(const [key,type] of Object.entries(m.models[group])){
            const field=m.defs[group].properties[key], spec=field['x-launch']
            const name=section+'.'+key
            if(group!=='ClockRequest'){
                expect(spec&&Object.keys(spec).every(k=>['option','opposite','scope','fallback'].includes(k)),
                       name+' unexpected launch annotation')
            }
            expect(spec&&spec.option&&field.default===undefined&&!m.defs[group].required?.includes(key),
                   name+' requires a sparse launch mapping')
            const flag='--'+spec.option
            const scope=spec.scope??'scene'
            expect(['scene','all','display','gpu','renderer'].includes(scope),name+' invalid launch scope')
            const schema=field.$ref?{...m.defs[field.$ref.split('/').at(-1)],...field}:field
            const values=type.union?.map(v=>v.literal)??(m.enums[type]?Object.values(m.enums[type]):undefined)
            const kind=type==='boolean'?'switch':type==='LaunchExtent'?'extent':
                type==='uint32'||type.union?'count':['float32','float64'].includes(type)?'number':
                type==='string'||m.enums[type]?'text':undefined
            expect(kind,name+' unsupported launch type '+JSON.stringify(type))
            const min=type.union?Math.min(...values):schema.minimum??schema.minLength
            const max=type.union?Math.max(...values):schema.maximum??schema.maxLength
            if(kind==='count'||kind==='number')
                expect(Number.isFinite(min)&&Number.isFinite(max)&&min<=max,name+' invalid range')
            const fallback=spec.fallback??(kind==='switch'?false:undefined)
            if(typeof fallback==='number')
                expect(fallback>=min&&fallback<=max&&(!values||values.includes(fallback)),name+' bad default')
            if(typeof fallback==='string'&&m.enums[type])
                expect(values.includes(fallback)&&values[0]===fallback,name+' invalid initial selection')
            if(kind==='extent'){
                const [w,h]=fallback.split('x').map(Number)
                const {width,height}=m.defs.LaunchExtent.properties
                expect(Number.isInteger(w)&&w>=width.minimum&&w<=width.maximum&&
                       Number.isInteger(h)&&h>=height.minimum&&h<=height.maximum,name+' invalid initial extent')
            }
            const entry={name,flag,scope,kind,min,max,values,fallback}
            if(spec.opposite){
                expect(kind==='switch',name+' opposing flags need a Boolean value')
                entry.opposite='--'+spec.opposite
                add({...entry,flag:entry.opposite,negative:true,opposite:flag})
            }
            add(entry)
        }
    }
    return options
}

function launchHeader(m){
    const options=launchOptions(m)
    const capital=word=>word[0].toUpperCase()+word.slice(1)
    const keyOf=o=>identifier(o.name.split('.').map(capital).join('')+(o.negative?'Off':''))
    expect(new Set(options.map(keyOf)).size===options.length,'Colliding host launch keys')
    const lines=[
        'namespace studio::contract {',
        'enum class LaunchScope { All, Scene, Display, Renderer, Gpu };',
        'enum class LaunchKind { Switch, Text, Count, Number, Extent };',
        'enum class LaunchKey {',...options.map(o=>'    '+keyOf(o)+','),'};',
        'struct LaunchField {',
        '    LaunchKey key;',
        '    std::string_view name, flag;',
        '    LaunchScope scope;',
        '    LaunchKind kind;',
        '    double low, high;',
        '    std::string_view fallback, choices;',
        '};',
        'inline constexpr LaunchField launchFields[]={'
    ]
    for(const option of options){
        const {name,flag,scope,kind,min,max,fallback}=option
        lines.push('    {'+['LaunchKey::'+keyOf(option),quote(name),quote(flag),'LaunchScope::'+capital(scope),'LaunchKind::'+capital(kind),
            min??0,max??0,quote(String(fallback??'')),quote(option.values?'|'+option.values.join('|')+'|':'')].join(', ')+'},')
    }
    lines.push('};',
        'inline constexpr const LaunchField* launchField(std::string_view flag) noexcept {',
        '    for(const auto& field:launchFields)if(field.flag==flag)return &field;',
        '    return nullptr;',
        '}',
        'namespace launchDefault {')
    for(const option of options){
        const [group,key]=option.name.split('.')
        const name=group+capital(key)
        if(typeof option.fallback==='number')lines.push('inline constexpr auto '+name+'='+option.fallback+';')
        if(option.kind==='extent'){
            const [w,h]=option.fallback.split('x').map(Number)
            lines.push('inline constexpr unsigned '+name+'Width='+w+', '+name+'Height='+h+';')
        }
    }
    for(const [name,part] of Object.entries(m.defs.LaunchExtent.properties)){
        lines.push('inline constexpr int '+name+'Low='+part.minimum+', '+name+'High='+part.maximum+';')
    }
    lines.push('} // namespace launchDefault','} // namespace studio::contract','')
    return lines
}
