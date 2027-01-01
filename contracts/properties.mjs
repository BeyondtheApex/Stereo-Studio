import { banner, cppFloat, quote } from './model.mjs'

const cppTypes = { bool:'bool', number:'float', unit:'float', vec3:'glm::vec3', quat:'glm::quat' }
const kinds = { bool:'Boolean', number:'Number', unit:'Unit', vec3:'Vector', quat:'Quaternion' }
const numeric = x => typeof x==='boolean'?String(x):cppFloat(x)
const vector = x => Array.isArray(x)?x.map(numeric).join(', '):numeric(x)
const packed = x => [...(Array.isArray(x)?x:x===undefined?[]:[Number(x)]),0,0,0,0].slice(0,4).map(cppFloat).join(', ')

function fieldsHeader({fields}) {
    const byType=new Map()
    for (const {fields:group,member,kind,default:value} of fields) {
        if (!group) continue
        if(!byType.has(group))byType.set(group,[])
        const init=kind==='quat'?[value[3],...value.slice(0,3)]:value
        byType.get(group).push('    '+cppTypes[kind]+' '+member+'{'+vector(init)+'};')
    }
    return banner+`#pragma once
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace studio::contract {
${[...byType].map(([group,lines])=>'struct '+group+' {\n'+lines.join('\n')+'\n};').join('\n')}
}
`
}

function cameraHeader({fields}) {
    const camera=fields.filter(f=>f.fields==='CameraFields')
    function copy(toWire) {
        return camera.map(f=>{
            const external=f.label.split('.')[1]
            const src='in.'+(toWire?f.member:external)
            const value=f.kind==='vec3'?'{'+[0,1,2].map(i=>src+'['+i+']').join(', ')+'}':src
            return '    out.'+(toWire?external:f.member)+'='+value+';'
        }).join('\n')
    }
    return banner+`#pragma once
#include "Fields.hpp"
#include "Outputs.hpp"

namespace studio::contract {
inline CameraFields toCameraFields(const wire::Camera& in) noexcept {
    CameraFields out;
${copy(false)}
    return out;
}
inline wire::Camera toWire(const CameraFields& in) noexcept {
    wire::Camera out;
${copy(true)}
    return out;
}
}
`
}

function registryHeader(model) {
    const {fields,limits,version,format}=model
    const entries=fields.map(f=>'    {PropertyId::'+f.token+', Slot::'+f.token+', Kind::'+kinds[f.kind]+', '+
        [quote(f.label),quote(f.unit),f.min,f.max,f.minLength,f.role,f.default!==undefined].join(', ')+
        ', {'+packed(f.default)+'}},')
    return banner+`#pragma once
#include <array>
#include <cstdint>
#include <string_view>

namespace studio::contract {
inline constexpr std::uint32_t major=${version.major}, minor=${version.minor};
inline constexpr std::string_view digest="${model.digest}";
inline constexpr std::string_view programFormat=${quote(format.format)};
inline constexpr std::uint32_t programVersion=${format.version};
${Object.entries(limits).map(([key,n])=>`inline constexpr std::uint32_t ${key}=${n};`).join('\n')}
enum class Kind : std::uint8_t { Number, Unit, Boolean, Vector, Quaternion };

// Only PropertyId can cross a process boundary. Slot is private to one build.
enum class PropertyId : std::uint32_t {
    Invalid=0,
${fields.map(f=>'    '+f.token+'='+f.id+',').join('\n')}
};
enum class Slot : std::uint16_t {
${fields.map(f=>'    '+f.token+',').join('\n')}
    None
};
struct Property {
    PropertyId id;
    Slot slot;
    Kind kind;
    std::string_view name,unit;
    double low,high,minLength;
    bool role,hasDefault;
    std::array<float,4> initial;
};
inline constexpr std::array<Property,${fields.length}> properties{{
${entries.join('\n')}
}};
static_assert(properties.size()==static_cast<std::size_t>(Slot::None));
constexpr const Property* find(std::string_view key) noexcept {
    for(const auto& field:properties)if(field.name==key)return &field;
    return nullptr;
}
constexpr const Property* find(PropertyId id) noexcept {
    std::size_t first=0,end=properties.size();
    while(first<end){
        const auto mid=first+(end-first)/2;
        if(properties[mid].id<id)first=mid+1;
        else end=mid;
    }
    return first<properties.size()&&properties[first].id==id ? &properties[first] : nullptr;
}
constexpr const Property* descriptor(Slot slot) noexcept {
    const auto key=static_cast<std::size_t>(slot);
    return key<properties.size()?&properties[key]:nullptr;
}
}
`
}

function bindingHeader({fields}) {
    const assign=f=>{
        const dest='out.'+f.target
        let rhs='v.x'
        if (f.kind==='bool')rhs='v.x>.5f'
        if (f.kind==='quat')rhs='glm::quat(v.w,v.x,v.y,v.z)'
        if (f.kind==='vec3') {
            if (f.minLength) rhs='directionOrUp(glm::vec3(v),'+cppFloat(f.minLength)+')'
            else rhs=f.storage==='array'?'{v.x,v.y,v.z}':'glm::vec3(v)'
        }
        return '    case Slot::'+f.token+': '+dest+'='+rhs+'; return true;'
    }
    const fetch=f=>{
        const src='in.'+f.target
        let rhs='readScalar('+src+')'
        if (f.kind==='quat')rhs='glm::vec4('+src+'.x,'+src+'.y,'+src+'.z,'+src+'.w)'
        if (f.kind==='vec3')rhs='glm::vec4('+src+'[0],'+src+'[1],'+src+'[2],0.f)'
        return '    case Slot::'+f.token+': return '+rhs+';'
    }
    const overrides=fields.filter(f=>f.roleDefault!==undefined||f.leadDefault!==undefined).map(f=>{
        const role=f.roleDefault, lead=f.leadDefault
        if (role!==undefined&&lead!==undefined&&role===lead) return '    out.'+f.target+'='+numeric(role)+';'
        return '    out.'+f.target+'=primary?'+numeric(lead??f.default)+':'+numeric(role??f.default)+';'
    })
    return banner+`#pragma once
#include "Properties.hpp"
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <optional>

namespace studio::contract {
// The input may be an interpolation between opposite non-zero keys.
inline glm::vec3 directionOrUp(glm::vec3 v,float limit) noexcept {
    return glm::dot(v,v)>limit*limit?glm::normalize(v):glm::vec3(0,1,0);
}
inline glm::vec4 readScalar(float x) noexcept { return glm::vec4(x,0,0,0); }
inline std::optional<glm::vec4> readScalar(std::optional<float> x) noexcept {
    if(x)return readScalar(*x);
    return std::nullopt;
}

// Prevalidated values only. These instantiate as direct member accesses.
// No use of offsetof on objects containing STL types or of a control-plane registry.
template<class State>
bool assign(Slot slot, State& out, glm::vec4 v) noexcept {
    switch(slot){
${fields.map(assign).join('\n')}
    case Slot::None: break;
    }
    return false;
}
template<class State>
std::optional<glm::vec4> read(Slot slot,const State& in) noexcept {
    switch(slot){
${fields.map(fetch).join('\n')}
    case Slot::None: break;
    }
    return std::nullopt;
}
template<class State>
void poseDefaults(State& out,bool primary) noexcept {
${overrides.join('\n')}
}
}
`
}

export function properties(model) {
    return {
        'src/contracts/generated/Properties.hpp':registryHeader(model),
        'src/contracts/generated/Fields.hpp':fieldsHeader(model),
        'src/contracts/generated/Camera.hpp':cameraHeader(model),
        'src/contracts/generated/Bindings.hpp':bindingHeader(model)
    }
}
