#include "runtime/StudioSource.hpp"
#include "contracts/generated/Bindings.hpp"
#include "contracts/generated/Native.hpp"
#include "contracts/generated/Camera.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include "contracts/Values.hpp"
#include "runtime/Program.hpp"
#include "bridge/compute/Asset.hpp"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>

using namespace studio;
using Json=nlohmann::json;
namespace {
void check(bool value,std::string_view what) {
    if(!value)throw std::runtime_error(std::string(what));
}
template<class F> void invalid(F&& f,std::string_view why) {
    try { f(); }
    catch (const std::exception&){return;}
    throw std::runtime_error("Unexpected acceptance: "+std::string(why));
}

void sharedDescription(){
    wire::SharedReceipt receipt{{0x12345678u,0xfedcba98u},wire::SharedState::Discarded},received{};
    auto encoded=native::pack(receipt);
    check(native::unpack(encoded,received)&&received==receipt,"Shared receipt changed");
    encoded.state=UINT32_MAX;
    check(!native::unpack(encoded,received),"Unknown shared state crossed the native bridge");
    wire::SharedBufferInfo src{},decoded{};
    src.deviceUUID[3]=UINT32_MAX;src.driverUUID[0]=0x89abcdefu;
    src.capacityBytes=1024;src.allocationBytes=1ll<<34;src.memoryTypeIndex=31;
    auto raw=native::pack(src);
    check(native::unpack(raw,decoded)&&src==decoded,"Shared memory description changed");
    for(int i=0;i<5;++i){
        auto bad=raw;
        if(i==0)bad.capacityBytes=3;
        if(i==1)bad.capacityBytes=UINT32_MAX;
        if(i==2)bad.allocationBytes=-1;
        if(i==3)bad.allocationBytes=1ll<<53;
        if(i==4)bad.memoryTypeIndex=32;
        check(!native::unpack(bad,decoded),"Invalid native storage metadata");
    }
}
void registry() {
    using namespace studio::contract;
    std::set<std::string_view> names;
    std::set<PropertyId> ids;
    check(!find("missing")&&!find(PropertyId::Invalid)&&!descriptor(Slot::None),"unregistered field");
    Evaluation e;
    for(const auto& p:properties) {
        check(ids.insert(p.id).second&&names.insert(p.name).second,"duplicate");
        check(find(p.name)==&p&&find(p.id)==&p&&descriptor(p.slot)==&p,p.name);
        const auto n=p.kind==Kind::Quaternion?4:p.kind==Kind::Vector?3:1;
        const std::array<double,4> mid={std::clamp(.5,p.low,p.high),.2,.3,.4};
        const auto values=std::span{mid}.first(n);
        check(!numberValue(p,{}),"empty property input");
        check(!numberValue(p,std::array{std::numeric_limits<double>::infinity()}),"non-finite");
        check(bool(booleanValue(p,true))==(p.kind==Kind::Boolean),"boolean coercion");
        auto v=p.kind==Kind::Boolean?booleanValue(p,true):numberValue(p,values);
        check(v.has_value()&&assign(p.slot,e,*v),p.name);
        const auto out=read(p.slot,e);
        check(out.has_value(),p.name);
        for(int i=0;i<n;++i)check(std::abs((*out)[i]-(*v)[i])<.000002f,p.name);
        if(p.kind!=Kind::Boolean){
            auto wrong=mid;
            wrong[0]=p.high+1;
            check(!numberValue(p,std::span{wrong}.first(n)),p.name);
        }
    }
    check(!assign(Slot::None,e,{})&&!read(Slot::None,e),"unbound slot");
    static_assert(find("camera.fov")->id==static_cast<PropertyId>(1005));
    static_assert(find(PropertyId::CameraPivot)->slot==Slot::CameraPivot);
    const auto* yaw=find("camera.yaw");
    check(yaw&&yaw->unit=="rad","yaw units");
    const auto a=Camera::from(wire::Camera{});
    auto b=toWire(a);
    check(a.fov==34.f&&a.ipd==.064f&&b.pivot[1]==1.285f&&b.yaw==a.yaw,"camera defaults");
    check(e.scene.look.blur==.5f&&e.scene.light.sky==.5f&&e.pose.leftGrip==.5f,
          "cross-component application");
}
void constantChanges(){
    using gpu::compute::constantsOnly;
    wire::ComputePlan before;
    wire::ComputeKernel kernel;
    kernel.name="first";
    kernel.params=std::vector<uint32_t>{1,2};
    before.steps.push_back({kernel});
    before.steps.push_back({wire::BufferFill{}});
    kernel.name="last";
    before.steps.push_back({kernel});
    before.buffers.resize(1);
    before.buffers.front().words.emplace(65536,0);
    before.images.emplace(1);
    before.images->front().words.emplace(16384,0);
    before.draws.emplace(1);
    auto next=before;
    auto first=[&]() -> auto& {return std::get<wire::ComputeKernel>(next.steps.front().value);};
    auto last=[&]() -> auto& {return std::get<wire::ComputeKernel>(next.steps.back().value);};
    auto reject=[&](auto mutate){
        next=before;
        first().params->front()++;
        mutate();
        check(!constantsOnly(before,next)&&!constantsOnly(next,before),"structural edit as constants");
    };
    check(!constantsOnly(before,before),"empty replacement");
    first().params->back()=0;
    last().params->front()=3;
    check(constantsOnly(before,next)&&constantsOnly(next,before),"multiple scalar edits");
    reject([&]{last().params.reset();});
    reject([&]{last().params->push_back(3);});
    reject([&]{last().module="different";});
    reject([&]{last().after.emplace().push_back("first");});
    reject([&]{last().ports.emplace_back();});
    reject([&]{last().threads.x++;});
    reject([&]{next.steps.back().value=wire::BufferCopy{};});
    reject([&]{std::get<wire::BufferFill>(next.steps[1].value).value++;});
    reject([&]{next.steps.pop_back();});
    reject([&]{next.version++;});
    reject([&]{next.buffers.front().words->back()++;});
    reject([&]{next.images->front().words->back()++;});
    reject([&]{next.readbacks.emplace();});
    reject([&]{next.draws->front().vertices.offset++;});
    auto& seed=before.buffers.front();
    seed.words.reset();
    auto& file=seed.blob.emplace();
    file.sha256.assign(64,'a');
    file.wordCount=65536;
    reject([&]{next.buffers.front().blob->sha256.back()='b';});
    reject([&]{next.buffers.front().blob->wordCount--;});
    reject([&]{next.buffers.front().blob.reset();});
}

void outputChanges(){
    GraphPlan a,b;
    check(a.sameOutputs(b),"absent output plans");
    wire::OutputPlan plan;
    auto& source=plan.pipelines.emplace_back();
    source.name="primary";
    auto& view=source.views.emplace_back();
    view.name="L";view.camera.emplace();
    auto& binding=plan.bindings.emplace_back();
    binding.view="L";binding.target="preview";
    a.outputs=std::make_shared<const wire::OutputPlan>(plan);
    check(!a.sameOutputs(b)&&!b.sameOutputs(a),"toggle outputs");
    b.outputs=std::make_shared<const wire::OutputPlan>(plan);
    check(a.outputs!=b.outputs&&a.sameOutputs(b),"redecoded equal output plans");
    binding.target="mirror";
    b.outputs=std::make_shared<const wire::OutputPlan>(plan);
    check(!a.sameOutputs(b),"same source with rerouted target");
    binding.target="preview";
    view.camera->yaw+=.1f;
    b.outputs=std::make_shared<const wire::OutputPlan>(plan);
    check(!a.sameOutputs(b),"nested camera change");
}
void program(const fs::path& file) {
    auto root=StudioSource::exportDocument(Program::read(file));
    root["contract"]=Json{{"major",1},{"minor",0}};
    auto trial=[&](const Json& j){return Program::decode(file,j.dump());};
    auto base=Json::parse(R"({"target":"camera.fov","keys":[
        {"t":0,"value":10,"ease":"linear"},{"t":1,"value":110,"ease":"step"}]})");
    root["tracks"]=Json::array({base});
    const auto p=trial(root);
    using Id=contract::PropertyId;
    check(p.targets(Id::CameraFov)&&!p.targets(Id::CameraPivot)&&!p.targets(Id::Invalid)
          &&!p.targets(Id(0xffffffff)),"cold property binding");
    Evaluation state;
    p.init(state);
    p.evaluate(.5f,state);
    check(state.scene.camera.fov==60.f,"linear");
    auto reject=[&](const char* reason,auto mutation){
        auto j=root;
        mutation(j);
        invalid([&]{trial(j);},reason);
        p.evaluate(.5f,state);
        check(state.scene.camera.fov==60.f,"rejection changed live program");
    };
    reject("future major",[](auto& j){j["contract"]["major"]=2;});
    reject("future minor",[](auto& j){j["contract"]["minor"]=999;});
    reject("float rounds back into range",[](auto& j){j["tracks"][0]["keys"][0]["value"]=9.99999999;});
    reject("time rounds back into take",[](auto& j){j["duration"]=1;j["tracks"][0]["keys"][1]["t"]=1.000000001;});
    reject("time collapses at float precision",[](auto& j){
        j["tracks"][0]["keys"][0]["t"]=.999999999;
    });
    reject("bool",[](auto& j){j["tracks"][0]["keys"][0]["value"]=true;});
    reject("vector for scalar",[](auto& j){j["tracks"][0]["keys"][0]["value"]={35};});
    reject("easing",[](auto& j){j["tracks"][0]["keys"][0]["ease"]="lerp";});
    reject("bad target",[](auto& j){j["tracks"][0]["target"]="camera.unknown";});
    reject("wrong operation",[](auto& j){j["tracks"][0]["extra"]=0;});
    reject("invalid projection",[](auto& j){j["outputs"]=Json::object();});
    reject("invalid bit depth",[](auto& j){j["output"]["bits"]=13;});
    reject("negative black",[](auto& j){j["output"]["blackLevel"]=-1;});
    reject("invalid hand",[](auto& j){j["timeline"][0]["position"]={1,2,false};});
    reject("event",[](auto& j){j["on"][0]["event"]="unknown";});
    reject("reaction extra key",[](auto& j){j["on"][0]["injected"]=true;});
    reject("limit reactions",[](auto& j){
        auto& items=j["on"];while(items.size()<=contract::maxReactions)items.push_back(Json(items[0]));
    });
    auto withReactions=root;
    withReactions["on"]=Json::parse(R"([
        {"event":"grab","action":"capture","value":1},
        {"event":"release","action":"exposure","value":-1.25},
        {"event":"enter","action":"style","value":3},
        {"event":"invalid","action":"pulse","value":1.5}])");
    auto reactive=trial(withReactions);
    PhysicsState inputs{};
    inputs.justGrabbed=true;
    inputs.contacts.entered=true;
    inputs.contacts.valid=true;
    EventState stateA{};
    reactive.react(inputs,stateA);
    check(stateA.capture&&stateA.style==3&&stateA.pulse==0&&stateA.exposureOffset==0,"event projection A");
    inputs.justGrabbed=false;
    inputs.justReleased=true;
    inputs.contacts.entered=false;
    inputs.contacts.valid=false;
    EventState stateB{};
    reactive.react(inputs,stateB);
    check(!stateB.capture&&stateB.style==-1&&stateB.pulse==1.5f&&stateB.exposureOffset==-1.25f,"event projection B");
    reject("duplicate",[&](auto& j){j["tracks"].push_back(base);});
    invalid([&]{ Program::role(root.at("tracks").get<std::vector<wire::PropertyTrackInput>>(),1); },"global tracks on role");
    root["tracks"][0]["target"]="actor.rightRotation";
    for(auto& key:root["tracks"][0]["keys"])key["value"]={0,0,0,1};
    auto role=Program::role(root.at("tracks").get<std::vector<wire::PropertyTrackInput>>(),1.f);
    check(role.targets(Id::ActorRightRotation)&&!role.targets(Id::CameraFov),"role binding");
    role.sampleRole(.5f,state);
    check(state.pose.rightRotation.w==1.f&&state.pose.rightGrip==.06f,"role defaults");
    reject("zero quaternion",[](auto& j){j["tracks"][0]["keys"][0]["value"]={0,0,0,0};});
}

// A second, independent interpolation reference. Different ease types,
// shifted grids and constant channels may all be interleaved in the source.
void sharing() {
    auto tracks=Json::parse(R"([
        {"target":"actor.leftWeight","keys":[{"t":0,"ease":"linear","value":0},{"t":1,"ease":"step","value":1}]},
        {"target":"actor.rightWeight","keys":[{"t":0,"ease":"inQuad","value":0},{"t":1,"ease":"step","value":1}]},
        {"target":"actor.feet","keys":[{"t":0,"ease":"linear","value":[0,4,-1]},{"t":1,"ease":"step","value":[4,0,3]}]},
        {"target":"actor.yaw","keys":[{"t":0.5,"ease":"linear","value":-2}]},
        {"target":"actor.leftRotation","keys":[{"t":0,"ease":"linear","value":[0,0,0,1]},{"t":1,"ease":"step","value":[0,1,0,0]}]},
        {"target":"actor.trackEyes","keys":[{"t":0,"ease":"step","value":false},{"t":0.5,"ease":"step","value":true}]},
        {"target":"actor.leftElbowWeight","keys":[{"t":0.25,"ease":"linear","value":0},{"t":0.75,"ease":"step","value":1}]},
        {"target":"actor.rightElbowWeight","keys":[{"t":0,"ease":"linear","value":0},{"t":0.5,"ease":"step","value":1},{"t":1,"ease":"step","value":0}]}
    ])");
    for(int order=0;order<2;++order){
        const auto p=Program::role(tracks.get<std::vector<wire::PropertyTrackInput>>(),1.f);
        check(p.trackCount()==tracks.size(),"lost a grouped track");
        Evaluation state;
        for(float t:{.25f,0.f,1.f,.5f,.125f,.75f,-1.f,1.5f,.375f,.25f}){
            p.sampleRole(t,state);
            const auto& pose=state.pose;
            const float u=std::clamp(t,0.f,1.f);
            check(pose.leftWeight==u&&pose.rightWeight==u*u,"unequal ease");
            check(pose.feet==glm::vec3(4*u,4-4*u,4*u-1)&&pose.yaw==-2,"vector or constant");
            check(std::abs(pose.leftRotation.y-std::sin(1.57079633f*u))<1e-6f,"rotation mixed as vector");
            check(pose.trackEyes==(u>=.5f),"step endpoint");
            check(pose.leftElbowWeight==std::clamp(2.f*u-.5f,0.f,1.f),"shifted endpoints");
            check(pose.rightElbowWeight==(u<.5f?2*u:u<1.f?1.f:0.f),"internal key");
        }
        std::reverse(tracks.begin(),tracks.end());
    }
}

// stdin is an out-of-process test harness only. The runtime never polls it.
void cross() {
    std::string line;
    while(std::getline(std::cin,line)) {
        Json result;
        try {
            auto msg=Json::parse(line);
            const auto& src=msg.at("data");
            if(msg.at("type")=="OutputPlan")result=src.get<wire::OutputPlan>();
            else if(msg.at("type")=="CastInput")result=src.get<wire::CastInput>();
            else if(msg.at("type")=="PropertyTrackInput")result=src.get<wire::PropertyTrackInput>();
            else if(msg.at("type")=="SkeletonInput")result=src.get<wire::SkeletonInput>();
            else if(msg.at("type")=="SequenceInput")result=src.get<wire::SequenceInput>();
            else if(msg.at("type")=="WorldInput")result=src.get<wire::WorldInput>();
            else if(msg.at("type")=="Output")result=src.get<wire::Output>();
            else if(msg.at("type")=="RuntimeReply")result=src.get<wire::RuntimeReply>();
            else if(msg.at("type")=="RuntimeCommand")result=src.get<wire::RuntimeCommand>();
            else if(msg.at("type")=="SharedBufferInfo")result=src.get<wire::SharedBufferInfo>();
            else if(msg.at("type")=="HandKey")result=src.get<wire::HandKey>();
            else if(msg.at("type")=="Lease")result=src.get<wire::Lease>();
            else if(msg.at("type")=="Reaction")result=src.get<wire::Reaction>();
            else if(msg.at("type")=="ContractVersion")result=src.get<wire::ContractVersion>();
            else if(msg.at("type")=="HostSurfaces")result=src.get<wire::HostSurfaces>();
            else if(msg.at("type")=="HostLaunch")result=src.get<wire::HostLaunch>();
            else if(msg.at("type")=="RuntimePlan")result=src.get<wire::RuntimePlan>();
            else if(msg.at("type")=="StartupContract")result=src.get<wire::StartupContract>();
            else if(msg.at("type")=="ProgramFormat")result=src.get<wire::ProgramFormat>();
            else if(msg.at("type")=="StudioDocument")result=src.get<wire::StudioDocument>();
            else if(msg.at("type")=="IR") {
                auto p=Program::decode("<memory>",src.dump());
                Evaluation e;
                p.init(e);
                result={{"fov",e.scene.camera.fov},{"tracks",p.trackCount()},
                        {"outputs",e.graph.outputs?e.graph.outputs->pipelines.size():0}};
            } else throw std::runtime_error("Unknown test record");
            std::cout<<Json{{"ok",true},{"data",result}}.dump()<<'\n';
        } catch(const std::exception& ex) {
            std::cout<<Json{{"ok",false},{"message",ex.what()}}.dump()<<'\n';
        }
    }
}
}

int main(int argc,char** argv)try {
    if(argc==2&&std::string_view(argv[1])=="--cross"){cross();return 0;}
    check(argc==2,"need a program");
    registry();
    sharedDescription();
    sharing();
    outputChanges();
    constantChanges();
    program(argv[1]);
    std::cout<<contract::properties.size()<<" fields bound, typed decoding and sampling passed\n";
    return 0;
} catch(const std::exception& ex) {
    std::cerr<<ex.what()<<'\n';
    return 1;
}
