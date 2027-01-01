import { banner, expect, identifier, refName, quote, cppFloat } from './model.mjs'

// Standard value types at the boundary. Keeping this header free of the JSON
// library also makes the render graph and a native plugin inexpensive clients.
const primitive = {uint32:'std::uint32_t',uint16:'std::uint16_t',int32:'std::int32_t',safeint:'std::int64_t',
                   float32:'float',float64:'double',boolean:'bool',string:'std::string'}
export const records=['BehaviorPlan','OutputPlan','Output','HandKey','ProgramFormat','ContractVersion','Lease','Reaction','ComputePlan','ComputeDocument',
    'TimeKey','Mark','InputTake','ClipLayerInput','MotionSourceInput','StartupContract','RuntimePlan','PresentationPlan','PresentationContract',
    'HostSurfaces','HostLaunch','RuntimeCommand','RuntimeReply','SharedBufferInfo','CommandTake','WorldInput','ContactPressure','WorldPaint','WorldInstance','SequenceInput','SensorInput','ShutterInput',
    'SkeletonInput','AnchorInput','DirectionInput','CastInput','PropertyTrackInput',
    'StageInput','CompiledStage','StudioDocument','RendererBindings']
const native = type => primitive[type]??identifier(type)
const item = (s,m) => s.$ref ? {...m.defs[refName(s)],...s}:s
const valuesOf = t => t.union?.map(u=>u.literal)
const defaultInitializer = (s,type,m) => {
    const x=s.default??s.const
    if (x===undefined) return ''
    if (Array.isArray(x)) return x.map(cppFloat).join(', ')
    if (m.enums[type]) {
        const code=Object.entries(m.enums[type]).find(([,value])=>value===x)
        expect(code,'Invalid enum default')
        return type+'::'+code[0]
    }
    return type==='float32'?cppFloat(x):quote(x)
}
// Untagged values must have disjoint JSON shapes. Select an arm before
// converting any data so an invalid component cannot fall through to a
// second representation or lose its field path.
function shapeUnion(m,label,type,s){
    // The emitter may combine primitive alternatives into a JSON type array.
    const arms=(s.anyOf??[]).flatMap(arm=>Array.isArray(arm.type)?arm.type.map(type=>({...arm,type})):[arm])
    expect(s.default===undefined&&type.union.length===arms.length,'Unsupported wire union '+label)
    const seen=[]
    const branches=type.union.map((part,i)=>{
        const arm=item(arms[i],m)
        let kind=arm.type,cpp,dep
        if(part.array){
            expect(kind==='array'&&['float32','float64'].includes(part.array)&&
                   arm.minItems!==undefined&&arm.maxItems!==undefined,label+' invalid array arm')
            const scalar=item(arm.items,m)
            expect(scalar.type==='number'&&Object.keys(scalar).every(k=>['$ref','type','minimum','maximum','description'].includes(k)),
                   label+' unsupported array element')
            // Keep heterogeneous track values at author precision until
            // property-specific validation has checked the exact endpoint.
            const number='double'
            cpp=arm.minItems===arm.maxItems?'std::array<'+number+', '+arm.minItems+'>':
                'std::vector<'+number+'>'
        }else if(m.models[part]||m.enums[part]){
            dep=part;cpp=native(part)
            kind=m.models[part]?'object':'string'
            expect(refName(arms[i])===part&&Object.keys(arms[i]).length===1,label+' unsupported enum or record arm')
        }else{
            const json={float32:'number',float64:'number',boolean:'boolean'}
            expect(json[part]&&json[part]===kind,'Unsupported wire union '+label)
            cpp=kind==='number'?'double':native(part)
        }
        if(!dep)for(const key of Object.keys(arm)){
            expect(['$ref','type','minimum','maximum','items','minItems','maxItems','x-normalize','description'].includes(key),
                label+' unsupported union constraint '+key)
        }
        for(const prior of seen)if(prior.kind===kind)
            expect(kind==='array'&&(arm.maxItems<prior.arm.minItems||arm.minItems>prior.arm.maxItems),
                   label+' ambiguous union arms')
        const branch={kind,cpp,dep,arm}
        seen.push(branch)
        return branch
    })
    for(const branch of branches){
        const {arm,kind}=branch
        let condition='v.is_'+kind+'()'
        if(kind==='array'&&branches.filter(b=>b.kind==='array').length>1)
            condition+=' && v.size()>='+arm.minItems+' && v.size()<='+arm.maxItems
        branch.condition=condition
    }
    return branches
}
function property(m,key,name) {
    const model=m.defs[key], type=m.models[key][name], s=item(model.properties[name],m)
    expect(type!==undefined,'Missing TypeSpec shape '+key+'.'+name)
    const required=model.required?.includes(name)??false
    // This scalar union is lossless. JSON spelling selects one branch and
    // the generated C++ type retains that branch through a round trip.
    const nameOrIndex=type.union?.length===2&&type.union.includes('string')&&type.union.includes('uint32')
    let abi=type, cpp, dep, unionBounds, entries, shape
    if (type.array) {
        let elem
        if(type.array.array) {
            // A mesh is a list of fixed-size tuples. The tuple length and
            // its component interval must both survive schema projection.
            const row=item(s.items,m)
            expect(s.minItems!==s.maxItems&&row.minItems>0&&row.minItems===row.maxItems&&primitive[type.array.array],
                key+'.'+name+' expected a list of fixed-size scalar arrays')
            elem='std::array<'+native(type.array.array)+', '+row.minItems+'>'
        } else {
            elem=native(type.array)
            dep=type.array
        }
        cpp=s.minItems!==undefined && s.maxItems===s.minItems
            ? 'std::array<'+elem+', '+s.minItems+'>':'std::vector<'+elem+'>'
    } else if(type.record) {
        expect(s.type==='object'&&s.additionalProperties?.$ref&&!Object.keys(s.properties).length,
               key+'.'+name+' expected a homogeneous dictionary')
        for(const extra of Object.keys(s.additionalProperties))
            expect(extra==='$ref'||extra==='description',key+'.'+name+' unsupported dictionary value constraint '+extra)
        const scalar=type.record==='string'
        expect(scalar||m.models[type.record]&&refName(s.additionalProperties)===type.record,
               key+'.'+name+' unsupported dictionary entry')
        if(!scalar)dep=type.record
        const element=scalar?item(s.additionalProperties,m):{}
        entries=[element,s.propertyNames??{type:'string'}]
        for (const part of scalar?entries:entries.slice(1)) {
            expect(part.type==='string','Dictionary keys and scalar values must be text')
            for(const c of Object.keys(part))
                expect(['$ref','type','minLength','maxLength','description'].includes(c),
                       key+'.'+name+' unsupported dictionary constraint '+c)
        }
        cpp='std::map<std::string, '+native(type.record)+'>'
    } else if (type.tag) {
        expect(m.enums[type.tag]?.[type.option]===type.literal,'Unknown enum discriminator')
        abi=type.tag
        cpp=native(abi)
    } else if (type.literal!==undefined) {
        abi=typeof type.literal==='string'?'string':'uint32'
        cpp=native(abi)
    } else if (nameOrIndex) {
        expect(required&&s.default===undefined,'Name/index unions must be required')
        const arms=(s.anyOf??[]).map(v=>item(v,m))
        const text=arms.find(v=>v.type==='string'),index=arms.find(v=>v.type==='integer')
        expect(arms.length===2&&text&&index,'Missing name/index types '+key+'.'+name)
        for(const arm of arms) for(const k of Object.keys(arm)){
            const constraints=arm===text?['minLength','maxLength']:['minimum','maximum']
            expect(['$ref','description','type',...constraints].includes(k),key+'.'+name+' unsupported union constraint '+k)
        }
        cpp='std::variant<std::string, std::uint32_t>'
        unionBounds=[text,index]
    } else if (type.union&&type.union.some(t=>t.literal===undefined)) {
        shape=shapeUnion(m,key+'.'+name,type,s)
        dep=shape.map(b=>b.dep)
        cpp='std::variant<'+shape.map(b=>b.cpp).join(', ')+'>'
    } else if (type.union) {
        expect(valuesOf(type).every(x=>Number.isSafeInteger(x)&&x>=0&&x<=0xffffffff),'Unsupported wire union '+key+'.'+name)
        abi='uint32'
        cpp=native(abi)
    } else {
        dep=type
        cpp=native(type)
    }
    // Bounded ASCII labels are copied into the producer's mailbox. The
    // generated C++ value stays trivially copyable, including optional replies.
    const inline=s['x-inline']===true
    if(inline){
        expect(required&&type==='string'&&s.pattern&&s.maxLength>0&&s.maxLength<=1024&&
            s.default===undefined,key+'.'+name+' expected bounded ASCII text')
        cpp='std::array<char, '+(s.maxLength+1)+'>'
    }
    const optional=!required&&s.default===undefined
    if (optional) cpp='std::optional<'+cpp+'>'
    const init=optional?'':type.tag?abi+'::'+identifier(type.option):defaultInitializer(s,abi,m)
    // Provide the same bound to native reserve/admission code. Fixed-size
    // arrays already expose it through their type. No instance storage.
    let declaration='    '+cpp+' '+identifier(name)+'{'+init+'};'
    if (type.array && s.maxItems!==undefined && s.maxItems!==s.minItems) {
        const member='max_'+identifier(name)
        expect(!Object.hasOwn(model.properties,member),key+' reserved capacity name '+member)
        declaration='    static constexpr std::size_t '+member+'='+s.maxItems+';\n'+declaration
    }
    const interval = (lo,hi) => '{'+(lo??'-std::numeric_limits<double>::max()')+', '+
        (hi??'std::numeric_limits<double>::max()')+'}'
    function bounds(schema) {
        const low=schema.minimum??schema.minItems??schema.minLength??schema.minProperties
        const high=schema.maximum??schema.maxItems??schema.maxLength??schema.maxProperties
        return low===undefined&&high===undefined?'{}':interval(low,high)
    }
    const element=s.items?bounds(item(s.items,m)):'{}'
    let params=element!=='{}'?', '+bounds(s)+', '+element:bounds(s)!=='{}'?', '+bounds(s):''
    if(type.array?.array)params=', '+bounds(s)+', '+element+', detail::Range'+bounds(item(item(s.items,m).items,m))
    if(entries)params=', '+bounds(s)+', '+bounds(entries[0])+', detail::Range'+bounds(entries[1])
    if(nameOrIndex)params=', '+unionBounds.map(bounds).join(', ')
    const dest=inline?'text_'+name:'x.'+name
    const decode=[...(inline?['    std::string '+dest+';']:[]),
                  '    r.field('+quote(name)+', '+dest+', '+required+params+');']
    if(shape){
        const bind=dest+(optional?'.emplace()':'')
        decode.length=0
        decode.push('    r.choice('+quote(name)+', '+required+', [&](const nlohmann::json& v){')
        for(const [i,branch] of shape.entries()){
            const arm=branch.arm,args=arm.items?', '+bounds(item(arm.items,m)):''
            decode.push('        '+(i?'else ':'')+'if('+branch.condition+')detail::load(v, '+
                bind+'.emplace<'+i+'>(), '+quote(name)+', '+bounds(arm)+args+');')
        }
        decode.push('        else detail::invalid('+quote(name)+');','    });')
    }
    if(s.pattern!==undefined){
        // Project a single positive ASCII character class only. Evaluate
        // TypeSpec's pattern during generation. No native regex engine.
        expect(type==='string'&&/^\^\[[A-Za-z0-9_.-]+\]\+\$$/.test(s.pattern),
               key+'.'+name+' unsupported text pattern')
        const test=new RegExp(s.pattern,'u')
        const signs=Array.from({length:128},(_,i)=>String.fromCharCode(i)).filter(c=>test.test(c)).join('')
        const input=dest
        const value=optional?'(*'+input+')':input
        decode.push('    if('+(optional?input+' && ':'')+'('+value+'.empty()||'+value+
                    '.find_first_not_of('+quote(signs)+')!=std::string::npos))detail::invalidField('+quote(name)+');')
    }
    if(inline)decode.push('    std::copy('+dest+'.begin(),'+dest+'.end(),x.'+name+'.begin());')
    const choices=(nameOrIndex||shape)?null:valuesOf(type)??(type.literal===undefined?null:[type.literal])
    if(type.tag) {
        expect(required,'A variant tag must be required')
        decode.push('    if(x.'+name+'!='+init+')detail::invalidField('+quote(name)+');')
    } else if(choices) {
        const invalid=choices.map(v=>(optional?'*':'')+'x.'+name+'!='+quote(v)).join(' && ')
        decode.push('    if('+(optional?'x.'+name+' && ':'')+invalid+')detail::invalidField('+quote(name)+');')
    }
    let output=(optional?'*':'')+'x.'+name
    let leaf=type,scalar=s
    while(leaf.array){leaf=leaf.array;scalar=item(scalar.items,m)}
    if(leaf==='float32'&&
       (Math.fround(scalar.minimum)<scalar.minimum||Math.fround(scalar.maximum)>scalar.maximum))
        output='detail::encodeNumbers('+output+', '+bounds(scalar)+')'
    const encode=inline?
        '    j['+quote(name)+']=std::string(x.'+name+'.begin(),std::find(x.'+name+'.begin(), x.'+name+".end(), '\\0'));":
        nameOrIndex||shape?
        '    '+(optional?'if(x.'+name+')':'')+'std::visit([&](const auto& v){j['+quote(name)+']=v;},'+output+');':
        '    '+(optional?'if(x.'+name+')':'')+'j['+quote(name)+']='+output+';'
    // Fail generation rather than silently ignoring a constraint no native
    // projection has implemented.
    const known=['type','const','enum','minimum','maximum','minLength','maxLength','items','minItems','maxItems',
        '$ref','anyOf','default','description','x-field','x-normalize','x-track','x-added-after','properties','additionalProperties','required']
    if(type.record)known.push('minProperties','maxProperties','propertyNames')
    if(type==='string')known.push('pattern')
    if(inline)known.push('x-inline')
    if((Object.values(m.models.HostLaunch??{}).includes(key)&&key!=='LaunchEvents')||
       (key==='RuntimeSettings'&&name==='simulation'))known.push('x-launch')
    for (const k of Object.keys(s)) expect(known.includes(k),key+'.'+name+' unsupported constraint '+k)
    return {declaration,decode:decode.join('\n'),encode,dep}
}

export function wire(m,roots=records,stem='Outputs') {
    const data=[],constants=[],converters=[], emitted=new Set(), pending=new Set()
    const enums=[],enumConverters=[],cfa=[]
    for (const [key,mapping] of Object.entries(m.enums)){
        const codes=Object.keys(mapping)
        expect(codes.length<=256,'Enum too large '+key)
        ;(key==='Cfa'?cfa:enums).push('enum class '+key+' : std::uint8_t { '+codes.join(', ')+' };',
            'inline constexpr std::string_view '+key+'Names[]{'+Object.values(mapping).map(quote).join(', ')+'};')
        enumConverters.push(`void from_json(const nlohmann::json& j, ${key}& value){
    value=parseSymbol<${key}>(j,${key}Names,"${key}");
}
void to_json(nlohmann::json& j, ${key} value){
    j=symbolName(value,${key}Names,"${key}");
}`)
    }
    // Native callers can compare a large record while handling one field
    // separately. Include every future field by default, including optionals.
    // The reload policy stays in C++ and does not change the transport.
    const separate=new Map([['ComputePlan','steps'],['ComputeKernel','params'],['RenderPipeline','nodes']])
    function comparison(key) {
        if(!separate.has(key))return ''
        const name=separate.get(key)
        const fields=Object.keys(m.defs[key].properties)
        expect(fields.includes(name)&&fields.length>1,key+' missing projected member '+name)
        const terms=fields.filter(k=>k!==name).map(k=>'this->'+k+'==other.'+k)
        return '    bool sameExcept'+name[0].toUpperCase()+name.slice(1)+'(const '+key+'& other) const {\n'+
            '        return '+terms.join(' &&\n               ')+';\n    }\n'
    }
    const decls=[]
    function emitVariant(key) {
        const {cases,variants,name,kind}=m.variants.get(key)
        for(const c of cases)emit(c)
        data.push('struct '+key+' { std::variant<'+cases.join(', ')+'> value; bool operator==(const '+key+'&) const = default; };')
        converters.push(`void from_json(const nlohmann::json& j, ${key}& x){
    ${kind} tag{};
    detail::Record(j,"${key}").field(${quote(name)},tag,true);
    switch(tag){
${cases.map((c,i)=>'    case '+kind+'::'+variants[i][name].option+': x.value=j.get<'+c+'>();return;').join('\n')}
    }
    detail::invalid("${key}");
}
void to_json(nlohmann::json& j, const ${key}& x){
    std::visit([&](const auto& v){j=v;},x.value);
}`)
    }
    function emit(key) {
        if(!key||emitted.has(key))return
        const variant=m.defs[key]?.anyOf??m.defs[key]?.oneOf
        if(!variant&&!m.models[key])return
        expect(!pending.has(key),'Recursive transport record '+key)
        pending.add(key)
        if(variant) {
            emitVariant(key)
            emitted.add(key)
            pending.delete(key)
            return
        }
        const version=m.defs[key].properties.version?.const
        if(Number.isSafeInteger(version))
            constants.push('inline constexpr std::uint32_t '+key+'Version='+version+';')
        const props=Object.keys(m.defs[key].properties).map(p=>property(m,key,p))
        for (const f of props) for(const dep of [f.dep].flat())emit(dep)
        data.push('struct '+key+' {\n'+props.map(f=>f.declaration).join('\n')+
            '\n    bool operator==(const '+key+'&) const = default;\n'+comparison(key)+'};')
        emitted.add(key)
        pending.delete(key)
        converters.push(`void from_json(const nlohmann::json& j, ${key}& value){
    ${key} x;
    detail::Record r(j,"${key}");
${props.map(p=>p.decode).join('\n')}
    if(!r.complete())r.unknown({${Object.keys(m.defs[key].properties).map(quote).join(', ')}});
    value=std::move(x);
}
void to_json(nlohmann::json& j, const ${key}& x){
    j=nlohmann::json::object();
${props.map(p=>p.encode).join('\n')}
}`)
    }
    for (const root of roots) {emit(root);expect(emitted.has(root),'No model '+root)}
    for (const key of [...Object.keys(m.enums),...emitted]){
        decls.push('void from_json(const nlohmann::json&, '+key+'&);',
            'void to_json(nlohmann::json&, '+(emitted.has(key)?'const '+key+'&':key)+');')
    }
    return {
        ...(cfa.length?{'src/contracts/generated/Cfa.hpp':banner+`#pragma once
#include <cstdint>
#include <string_view>

namespace studio::wire {
${cfa.join('\n')}
}
`,
        }:{}),
        ['src/contracts/generated/'+stem+'.hpp']:banner+`#pragma once
${cfa.length?'#include "Cfa.hpp"\n':''}#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <variant>

namespace studio::wire {
${constants.join('\n')}
${enums.join('\n')}

${data.join('\n')}
}
`,
        ['src/contracts/generated/'+stem+'Json.hpp']:banner+`#pragma once
#include "${stem}.hpp"
#include <nlohmann/json_fwd.hpp>

namespace studio::wire {
${decls.join('\n')}
}
`,
        ['src/contracts/generated/'+stem+'Json.cpp']:banner+`#include "${stem}Json.hpp"
#include "../Decode.hpp"

namespace studio::wire {
namespace {
template<class T,std::size_t N>
T parseSymbol(const nlohmann::json& j,const std::string_view (&names)[N],const char* type){
    if(j.is_string()){
        const auto& v=j.get_ref<const std::string&>();
        for(std::size_t i=0;i<N;++i)if(v==names[i])return static_cast<T>(i);
    }
    detail::invalid(type);
}
template<class T,std::size_t N>
std::string_view symbolName(T v,const std::string_view (&names)[N],const char* type){
    const auto index=static_cast<std::size_t>(v);
    if(index>=N)detail::invalid(type);
    return names[index];
}
}
${enumConverters.join('\n')}
${converters.join('\n')}
}
`
    }
}
