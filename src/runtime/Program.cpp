#include "Program.hpp"
#include "StudioSource.hpp"
#include "contracts/Vector.hpp"
#include "contracts/Values.hpp"
#include "contracts/generated/Bindings.hpp"
#include "Startup.hpp"
#include "core/Path.hpp"
#include "core/Digest.hpp"
#include "World.hpp"
#include "ShaderBundle.hpp"
#include "FilterPlan.hpp"
#include "capture/SensorIR.hpp"
#include <cctype>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cmath>
#include <set>
#include <sstream>
#include <string_view>
#include <type_traits>

namespace studio {
using glm::vec3;using glm::vec4;using glm::quat;
vec3 Camera::eye()const{
    return pivot+distance*vec3(std::sin(yaw)*std::cos(pitch),std::sin(pitch),std::cos(yaw)*std::cos(pitch));
}
StereoView Camera::views(float aspect)const{
    StereoView s;auto center=eye(),forward=glm::normalize(pivot-center);
    auto side=glm::normalize(glm::cross(forward,vec3(0,1,0)));
    float h=std::tan(glm::radians(fov)*.5f)*s.nearPlane,w=h*aspect;
    for(uint32_t i=0;i<2;++i){
        float offset=(float(i)-.5f)*ipd;
        s.eye[i]=center+side*offset;
        float sx=-s.nearPlane*offset/convergence;
        auto proj=glm::frustumRH_ZO(-w+sx,w+sx,-h,h,s.nearPlane,s.farPlane);
        proj[1][1]*=-1;
        s.vp[i]=proj*glm::lookAtRH(s.eye[i],s.eye[i]+forward,vec3(0,1,0));
    }
    return s;
}
std::string GraphPlan::summary()const{
    std::string s;for(auto& n:nodes){if(!s.empty())s+=" | ";s+=n;}return s;
}
namespace {
using namespace std::literals;
using wire::Ease;
using contract::Slot;
using contract::Kind;
// Runtime-only hand samples. Authored cameras have their own bound channels.
struct HandSample {float t{};vec3 target{};bool grip{};};
struct Sample {float t{};vec4 v{};Ease ease{};};
struct Curve {
    Slot slot=Slot::None;
    bool spherical{};
    std::vector<Sample> keys;
};
struct Command {wire::EventName event;wire::Action action;float value{};};
vec4 propertyValue(const contract::Property& p,const wire::PropertyKey& k){
    const auto result=std::visit([&](const auto& value){
        using T=std::remove_cvref_t<decltype(value)>;
        if constexpr(std::is_same_v<T,bool>)return contract::booleanValue(p,value);
        else if constexpr(std::is_same_v<T,double>)return contract::numberValue(p,std::array{value});
        else return contract::numberValue(p,value);
    },k.value);
    if(!result)throw std::runtime_error("Invalid property value: "+std::string(p.name));
    return *result;
}
float ease(Ease kind,float a){
    switch(kind){
        case Ease::step:return 0;
        case Ease::linear:return a;
        case Ease::smooth:return a*a*(3-2*a);
        case Ease::inQuad:return a*a;
        case Ease::outQuad:return a*(2-a);
        case Ease::inOutCubic:{float x=1-a;return a<.5f?4*a*a*a:1-4*x*x*x;}
    }
    throw std::logic_error("Unimplemented interpolation");
}
// Decode-time layout. A timeline is shared only if the float keys and
// segment easings agree exactly. Sampling does not depend on the previous
// time or on who is reading the immutable Program.
struct Destination {
    Slot slot;
    std::uint16_t uniform;
    bool spherical;
    void write(Evaluation& out,vec4 value)const noexcept {
        if(slot==Slot::None)out.scene.userValues[uniform]=value;
        else contract::assign(slot,out,value);
    }
};
struct Constant { Destination dest; vec4 value; };
struct Knot {float t; Ease ease;};
struct Timeline {
    std::vector<Knot> knots;
    std::vector<Destination> dests;
    std::vector<vec4> samples; // key-major rows for two contiguous reads
    bool matches(const Curve& track)const noexcept {
        const auto& keys=track.keys;
        if(keys.size()!=knots.size())return false;
        for(std::size_t i=0;i<keys.size();++i)
            if(knots[i].t!=keys[i].t||knots[i].ease!=keys[i].ease)return false;
        return true;
    }
    void evaluate(float t,Evaluation& out)const {
        const auto count=dests.size();
        if(t<=knots.front().t||t>=knots.back().t){
            const auto* row=samples.data()+(t<=knots.front().t?0:samples.size()-count);
            for(std::size_t i=0;i<count;++i)dests[i].write(out,row[i]);
            return;
        }
        auto next=std::upper_bound(knots.begin(),knots.end(),t,[](float f,const Knot& a){return f<a.t;});
        const auto& prev=next[-1];
        const float u=ease(prev.ease,(t-prev.t)/(next->t-prev.t));
        const auto* row=samples.data()+(next-knots.begin()-1)*count;
        for(std::size_t i=0;i<count;++i){
            const auto a=row[i],b=row[i+count];
            if(dests[i].spherical){
                auto asQuat=[](vec4 v){return quat(v.w,v.x,v.y,v.z);};
                auto q=glm::normalize(glm::slerp(asQuat(a),asQuat(b),u));
                dests[i].write(out,vec4(q.x,q.y,q.z,q.w));
            }else dests[i].write(out,glm::mix(a,b,u));
        }
    }
};
struct Tracks {
    std::array<bool,contract::properties.size()> bound{};
    std::vector<Constant> constants;
    std::vector<Timeline> timelines;
    std::uint32_t count{};
    bool active{};
    void compile(const std::vector<Curve>& curves) {
        active=!curves.empty();
        std::vector<std::vector<const Curve*>> members;
        std::uint16_t uniform=0;
        for(const auto& curve:curves){
            Destination dest{curve.slot,0,curve.spherical};
            if(curve.slot==Slot::None)dest.uniform=uniform++;
            else ++count;
            if(curve.keys.size()==1){
                constants.push_back({dest,curve.keys.front().v});
                continue;
            }
            std::size_t index=0;
            while(index<timelines.size()&&!timelines[index].matches(curve))++index;
            if(index==timelines.size()){
                members.emplace_back();
                auto& times=timelines.emplace_back().knots;
                times.reserve(curve.keys.size());
                for(auto& k:curve.keys)times.push_back({k.t,k.ease});
            }
            members[index].push_back(&curve);
            timelines[index].dests.push_back(dest);
        }
        for(std::size_t i=0;i<timelines.size();++i){
            auto& group=timelines[i];
            group.samples.reserve(group.knots.size()*members[i].size());
            for(std::size_t k=0;k<group.knots.size();++k)
                for(auto* curve:members[i])group.samples.push_back(curve->keys[k].v);
        }
    }
    void evaluate(float t,Evaluation& out)const {
        for(const auto& c:constants)c.dest.write(out,c.value);
        for(const auto& group:timelines)group.evaluate(t,out);
    }
};
} // namespace
struct Program::Data {
    struct Origin {
        fs::path path;
        size_t bytes;
        assets::Digest content;
        Origin(const fs::path& file,std::string_view source):
            path(fs::absolute(file)),bytes(source.size()),content(assets::digest(std::as_bytes(std::span(source)))){}
        bool operator==(const Origin&)const=default;
    };
    std::optional<Origin> origin;
    StudioSource source;
    bool presentation{};
    std::unique_ptr<const wire::BehaviorPlan> behaviors;
    double declaredDuration{};
    std::unique_ptr<const wire::SkeletonInput> skeleton;
    std::unique_ptr<const wire::CastInput> cast;
    std::unique_ptr<const wire::SequenceInput> sequence;
    std::unique_ptr<const wire::RuntimePlan> runtime;
    std::shared_ptr<const World> world;
    GraphPlan graph;
    CaptureOutputs output;
    float seconds=0,history=0;
    std::vector<HandSample> input;
    Tracks tracks;
    ShaderInterface shader;
    fs::path moduleFolder;
    std::vector<Command> actions;
    uint32_t keys{};
    bool rightCurl{},customLook{},rightOrient{};
};
Program::Program():data(std::make_shared<Data>()){}
Program::~Program()=default;
Program::Program(Program&&)noexcept=default;
Program& Program::operator=(Program&&)noexcept=default;
const StudioSource& Program::source()const{return data->source;}
bool Program::sameRuntime(const Program& next)const{return data==next.data||data->source.sameRuntime(next.data->source);}
bool Program::sameStage(const Program& next)const{return data==next.data||data->source.sameStage(next.data->source);}
bool Program::sameSource(const Program& next)const{return data==next.data||data->source==next.data->source;}
bool Program::hasPresentation()const noexcept{return data->presentation;}
bool Program::hasReactions()const noexcept{return !data->actions.empty();}
const wire::BehaviorPlan* Program::behaviors()const noexcept{return data->behaviors.get();}
const ShaderInterface& Program::shaderInterface()const noexcept{return data->shader;}
const wire::OutputPlan* Program::outputs()const noexcept{return data->graph.outputs.get();}
const wire::ComputePlan* Program::compute()const noexcept{
    return data->graph.compute?&data->graph.compute->plan():nullptr;
}
double Program::declaredDuration()const noexcept{return data->declaredDuration;}
const wire::SkeletonInput* Program::skeletonInput()const noexcept{return data->skeleton.get();}
const wire::CastInput* Program::castInput()const noexcept{return data->cast.get();}
const wire::SequenceInput* Program::sequenceInput()const noexcept{return data->sequence.get();}
const wire::RuntimePlan* Program::runtime()const noexcept{return data->runtime.get();}
static void parseTracks(Program::Data& d,std::span<const wire::PropertyTrackInput> tracks,
                        bool actor,std::vector<Curve>& curves){
    auto& seen=d.tracks.bound;
    ensure(tracks.size()<=seen.size(),"Track limit");
    curves.reserve(tracks.size());
    for(const auto& obj:tracks){
        const auto& path=obj.target;
        const auto* spec=contract::find(path);
        if(!spec)throw std::runtime_error("Unknown animation target "+path);
        ensure(!actor||spec->role,"Only actor tracks are valid on cast members");
        if(spec->slot==Slot::ContactPressure)ensure(d.world&&d.world->pressure,
            "contact.pressure requires a pressure-enabled hand");
        auto& bound=seen[static_cast<size_t>(spec->slot)];
        if(bound)throw std::runtime_error("Overlapping tracks "+path);
        bound=true;
        auto& curve=curves.emplace_back();
        curve.slot=spec->slot;curve.spherical=spec->kind==Kind::Quaternion;
        const auto& keys=obj.keys;
        ensure(keys.size()>=contract::minKeys&&keys.size()<=contract::maxKeys,"Track size: "+path);
        curve.keys.reserve(keys.size());
        for(const auto& k:keys){
            ensure(k.t>=0&&k.t<=d.declaredDuration,"Invalid key time");
            const auto t=float(k.t);
            if(!curve.keys.empty()&&t<=curve.keys.back().t)
                throw std::runtime_error("Track times must increase after float conversion: "+path);
            const auto value=propertyValue(*spec,k);
            ensure(spec->kind!=Kind::Boolean||k.ease==Ease::step,"Boolean keys require step interpolation");
            curve.keys.push_back({t,value,k.ease});++d.keys;
        }
    }
    d.rightOrient=seen[static_cast<size_t>(Slot::ActorRightRotationWeight)];
    d.rightCurl=seen[static_cast<size_t>(Slot::ActorRightGrip)];
    d.customLook=seen[static_cast<size_t>(Slot::ActorLookAt)];
}

Program Program::role(std::span<const wire::PropertyTrackInput> tracks,double duration){
    Program p;auto& d=*p.data;
    d.declaredDuration=duration;d.seconds=float(duration);
    std::vector<Curve> curves;
    parseTracks(d,tracks,true,curves);
    d.tracks.compile(curves);
    return p;
}
void Program::finish(Evaluation& out,Overrides edits)const noexcept {
    out.rightOrient=data->rightOrient;out.rightCurl=data->rightCurl;out.customLook=data->customLook;
    for(const auto& cell:edits){
        if(cell.enabled){
            contract::assign(cell.slot,out,cell.value);
            out.rightOrient|=cell.slot==Slot::ActorRightRotationWeight;
            out.rightCurl|=cell.slot==Slot::ActorRightGrip;
            out.customLook|=cell.slot==Slot::ActorLookAt;
        }else if(cell.restore)contract::assign(cell.slot,out,cell.fallback);
    }
    if(out.leftHold)out.pose.leftGrip=.76f;
}
void Program::sampleRole(float seconds,Evaluation& out,Overrides edits)const{
    const float t=std::clamp(seconds,0.f,data->seconds);
    out.fingerFit={1.f,1.f};out.leftHold=false;
    out.pose={};out.pose.time=t;contract::poseDefaults(out,false);
    out.scene.target={};out.scene.grip=false;
    if(data->tracks.active)data->tracks.evaluate(t,out);
    finish(out,edits);
    out.pose.rightTarget=out.scene.target;
    if(!out.rightCurl&&out.scene.grip)out.pose.rightGrip=.56f;
    if(!out.customLook)out.pose.lookWeight=0;
}

Program Program::read(const fs::path& file){
    return read(core::Document::read(file,maxSourceBytes));
}
Program Program::read(core::Document&& document){
    ensure(document.size()<=maxSourceBytes,"Program too large");
    auto program=StudioSource::compile(document.path(),std::move(document).take());
    if(!document.originalBytes().empty()&&!program.data->graph.compute&&!program.data->graph.sampling)
        program.data->origin.emplace(document.path(),document.originalBytes());
    return program;
}
Program Program::decode(const fs::path& file,std::string_view source){
    ensure(!source.empty()&&source.size()<=maxSourceBytes,"Empty or oversized program");
    return StudioSource::compile(file,core::Document::parse(source));
}
Program Program::reload(const fs::path& file,std::string_view source,const Snapshot& active,bool& reused){
    reused=false;
    ensure(!source.empty()&&source.size()<=maxSourceBytes,"Empty or oversized program");
    Data::Origin incoming(file,source);
    if(auto previous=active.state.lock();previous&&previous->origin==incoming){
        reused=true;
        return Program(previous);
    }
    auto next=decode(file,source);
    // These plans read external modules during compile. Scene shaders and
    // actor imports are checked separately on every Candidate::build.
    if(!next.data->graph.compute&&!next.data->graph.sampling)next.data->origin=std::move(incoming);
    return next;
}
Program Program::compile(const fs::path& file,StudioSource source){
    Program p;auto& d=*p.data;
    d.source=std::move(source);
    auto input=d.source.read();
    d.declaredDuration=input.duration;
    d.seconds=float(input.duration);
    auto retain=[]<class T>(std::optional<T>& value,std::unique_ptr<const T>& output){
        if(value)output=std::make_unique<const T>(std::move(*value));
    };
    if(input.runtime)startup::validate(*input.runtime);
    retain(input.runtime,d.runtime);
    retain(input.sequence,d.sequence);
    retain(input.skeleton,d.skeleton);
    retain(input.cast,d.cast);
    retain(input.behaviors,d.behaviors);
    const auto end=d.sequence&&d.sequence->time?d.sequence->time->back().at:input.duration;
    d.world=World::compile(std::move(input.world),input.duration,end);
    std::vector<Curve> curves;
    if(input.tracks)parseTracks(d,*input.tracks,false,curves);
    if(input.shading){
        auto& shader=*input.shading;
        d.shader.module=std::move(shader.module);
        d.shader.filters=std::move(shader.filters);
        d.moduleFolder=file.parent_path()/".studio"/"pipelines"/d.shader.module;
        static_assert(wire::CompiledStage::max_params==std::tuple_size_v<decltype(Scene::userValues)>);
        d.shader.fields.reserve(shader.params.size());
        std::set<std::string> fields;
        for(const auto& field:shader.params){
            ensure(!std::isdigit(static_cast<unsigned char>(field.name.front()))&&fields.insert(field.name).second,
                   "Invalid or duplicate shader field "+field.name);
            d.shader.fields.emplace_back(field.name,field.width);
            auto& curve=curves.emplace_back();
            curve.keys.reserve(field.keys.size());
            for(const auto& key:field.keys){
                const auto t=float(key.t);
                ensure(key.t<=input.duration&&(curve.keys.empty()?key.t==0:t>curve.keys.back().t),
                       "Shader curve must start at zero and increase within the take: "+field.name);
                ensure(key.value.size()==field.width,"Wrong shader vector size: "+field.name);
                vec4 value(0.f);
                for(uint32_t i=0;i<field.width;++i)value[i]=key.value[i];
                curve.keys.push_back({t,value,key.ease});++d.keys;
            }
        }
    }
    d.tracks.compile(curves);
    d.graph=compileGraph(input.nodes,d.shader,std::move(input.outputs));
    d.presentation=bool(input.presentation);
    if(input.presentation&&input.presentation->transform)
        d.graph.sampling=std::make_shared<const gpu::compute::TemporalAsset>(std::move(*input.presentation->transform),file);
    if(input.compute){
        auto& plan=*input.compute;
        ensure((plan.draws&&!plan.draws->empty())||plan.palette,"Scene compute needs a graphics consumer");
        ensure(!plan.readbacks||plan.readbacks->empty(),"Readback exports require a standalone compute program");
        d.graph.compute=std::make_shared<const gpu::compute::Asset>(std::move(plan),file);
    }
    if(input.samples)d.graph.samples=*input.samples;
    d.history=input.history;
    d.graph.temporal=d.history>0;
    d.graph.effectStrength=input.customStrength;
    d.input.reserve(input.timeline.size());
    for(const auto& key:input.timeline){
        const auto t=float(key.t);
        ensure(key.t<=input.duration&&(d.input.empty()?key.t==0:t>d.input.back().t),"Unsorted timeline or invalid origin");
        d.input.push_back(HandSample{t,vectorOf(key.position),key.grip});
    }
    d.actions.reserve(input.on.size());
    for(const auto& reaction:input.on){
        std::visit([&](const auto& c){
            d.actions.push_back({c.event,c.action,static_cast<float>(c.value)});
        },reaction.value);
    }
    const auto& out=input.output;
    ensure(out.exr||out.preview||out.dng,"Select at least one capture format");
    ensure(out.blackLevel<=(1u<<out.bits)-2,"Invalid sensor black level");
    auto& o=d.output;
    o.exr=out.exr;o.preview=out.preview;o.dng=out.dng;
    o.exposureEV=out.exposureEV;o.cfa=out.cfa;
    o.bits=uint16_t(out.bits);o.blackLevel=out.blackLevel;o.gain=out.gain;o.readNoise=out.readNoise;
    if(d.sequence&&d.sequence->sensor)applySensorIR(*d.sequence->sensor,o);
    return p;
}
void Program::init(Evaluation& out)const{
    out=Evaluation{};
    out.scene.world=data->world;out.scene.physics=data->world->physics;out.scene.propColor=data->world->color;
    out.graph=data->graph;out.scene.output=data->output;out.scene.look.history=data->history;
    out.rightOrient=data->rightOrient;out.rightCurl=data->rightCurl;out.customLook=data->customLook;
    evaluate(0,out);
}
void Program::prepare(float seconds,Evaluation& out)const{
    auto t=std::clamp(seconds,0.f,data->seconds);
    const auto& keys=data->input;
    auto next=std::upper_bound(keys.begin(),keys.end(),t,[](float a,const HandSample& k){return a<k.t;});
    auto& a=next==keys.begin()?keys.front():next[-1];
    out.scene.target=a.target;out.scene.grip=a.grip;
    if(next!=keys.end()&&next!=keys.begin())
        out.scene.target=glm::mix(a.target,next->target,ease(Ease::smooth,(t-a.t)/(next->t-a.t)));
    out.fingerFit={1.f,1.f};out.leftHold=false;
    out.pose={};out.pose.time=t;contract::poseDefaults(out,true);
    if(data->tracks.active)data->tracks.evaluate(t,out);
}
void Program::evaluate(float seconds,Evaluation& out)const{
    prepare(seconds,out);
    finish(out,{});
}
void Program::react(const PhysicsState& s,EventState& state)const{
    const auto active=[&](wire::EventName event){
        switch(event){
            case wire::EventName::grab:return s.justGrabbed;
            case wire::EventName::release:return s.justReleased;
            case wire::EventName::enter:return s.contacts.entered;
            case wire::EventName::exit:return s.contacts.exited;
            case wire::EventName::invalid:return !s.contacts.valid;
        }
        return false;
    };
    for(const auto& c:data->actions)if(active(c.event)){
        switch(c.action){
            case wire::Action::pulse:state.pulse=c.value;break;
            case wire::Action::capture:state.capture=true;break;
            case wire::Action::style:state.style=int(c.value);break;
            case wire::Action::exposure:state.exposureOffset=c.value;break;
        }
    }
}
bool Program::targets(contract::PropertyId id) const noexcept {
    const auto* field=contract::find(id);
    return field&&data->tracks.bound[std::size_t(field->slot)];
}
uint32_t Program::trackCount()const{return data->tracks.count;}
uint32_t Program::keyCount()const{return data->keys+uint32_t(data->input.size());}
float Program::duration()const{return data->seconds;}
const std::string& Program::shaderModule()const{return data->shader.module;}
std::string Program::summary()const{return data->graph.summary();}
void Program::save(const fs::path& file)const{
    ensure(!fs::exists(file),"Refusing to overwrite existing program");
    if(!file.parent_path().empty())fs::create_directories(file.parent_path());
    if(data->graph.compute)data->graph.compute->publish(file);
    if(data->graph.sampling)data->graph.sampling->publish(file);
    if(!data->shader.module.empty()){
        auto dest=file.parent_path()/".studio"/"pipelines"/data->shader.module;
        saveShaders(data->shader,data->moduleFolder,dest);
    }
    data->source.save(file);
}
} // namespace studio
