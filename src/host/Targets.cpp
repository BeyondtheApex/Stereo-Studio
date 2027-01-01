#include "Targets.hpp"
#include "core/Check.hpp"
#include <algorithm>
#include <cmath>
#include <exception>
#include <set>

namespace studio::host {
namespace {
void validate(const OutputAdapter& adapter,const AcquiredOutput& out,const render::Sample& sample){
    auto& t=adapter.target;
    ensure(out.image&&out.version==sample.sequence&&out.image->layers==t.layers&&
           out.image->format==t.format&&out.image->extent.width==t.extent.width&&
           out.image->extent.height==t.extent.height,"Stale output acquisition");
    ensure(out.projections.has_value()==(t.kind==wire::TargetKind::XR),"Missing or unexpected prediction");
    if(auto& p=out.projections){
        ensure(p->predictedTimeNs>0&&p->predictedTimeNs==sample.predictedNs&&
               p->vp.size()==t.projections.size()&&p->eyes.size()==p->vp.size()&&
               p->nearPlane>0&&p->farPlane>p->nearPlane&&std::isfinite(p->farPlane),"Stale output prediction");
        auto finite=[](const auto& v){
            for(int i=0;i<v.length();++i)if(!std::isfinite(v[i]))return false;
            return true;
        };
        for(auto& mat:p->vp)for(int i=0;i<4;++i)ensure(finite(mat[i]),"Invalid projection matrix");
        for(auto& eye:p->eyes)ensure(finite(eye),"Invalid projected eye");
    }
}
}
Targets::Targets(Device& d,std::span<const Target> targets):device(d){
    std::set<void*> owners;
    std::set<std::string> units;
    std::set<std::string_view> names;
    for(auto& route:targets){
        auto& a=route.adapter;
        auto& t=a.target;
        ensure(a.ops&&a.ops->acquire&&a.ops->submitted&&a.owner&&owners.insert(a.owner).second,
               "Missing or duplicate target adapter");
        ensure(units.insert(route.unit).second&&names.insert(t.name).second,"Ambiguous output binding");
        const bool pending=a.optional&&a.ops->probe&&a.ops->replace&&!t.format&&!t.extent.width&&!t.extent.height;
        ensure(t.layers&&(pending||(t.usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)),"Target lacks color attachment usage");
        if(t.kind==wire::TargetKind::XR){
            ensure(t.projections.size()==t.layers,"Projection count mismatch");
            std::vector<bool> seen(t.layers);
            for(auto i:t.projections){
                ensure(i<t.layers&&!seen[i],"Duplicate or invalid projection mapping");
                seen[i]=true;
            }
        }else ensure(t.projections.empty(),"Unexpected projection mapping");
        slots.push_back({route});
    }
    acquired.reserve(slots.size());
    changed=!slots.empty();
}
Targets::~Targets(){finish(false);}
bool Targets::probe(){
    ensure(!holding,"Cannot negotiate an acquired output");
    for(auto& slot:slots){
        auto& a=slot.route.adapter;
        slot.eligible=true;
        if(!a.ops->probe)continue;
        auto next=a.ops->probe(a.owner,a.optional);
        if(next.state==OutputChange::Current)continue;
        if(next.state==OutputChange::Unavailable||!next.extent.width||!next.extent.height||
           !(next.usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)||!a.ops->replace||!a.ops->replace(a.owner)){
            slot.eligible=false;
            if(!a.optional)return false;
            continue;
        }
        auto& t=a.target;
        changed|=t.extent.width!=next.extent.width||t.extent.height!=next.extent.height||
            (next.format&&t.format!=next.format);
        if(next.format)t.format=next.format;
        t.extent=next.extent;
        t.usage=next.usage;
    }
    return true;
}
render::Session::Prepared Targets::bind(const render::Session::Prepared& program)const{
    std::vector<render::BindingTarget> bindings;
    for(auto& slot:slots){
        auto& route=slot.route;
        auto& t=route.adapter.target;
        auto units=program.units();
        auto it=std::ranges::find(units,route.unit);
        ensure(it!=units.end(),"Missing target pipeline "+route.unit);
        auto& plan=program.plan(uint32_t(it-units.begin()));
        auto port=plan.output(route.output);
        ensure(plan.description().outputs[port].view.count==t.layers,"Target layer count mismatch");
        ensure(program.terminal(uint32_t(it-units.begin()),port),"Cannot display a non-terminal root");
        if(t.format)bindings.push_back({route.unit,{port,t.format,t.extent}});
    }
    return program.targets(bindings);
}
void Targets::installed(render::Session& session){
    ensure(!holding,"Cannot switch acquired outputs");
    for(auto& slot:slots){
        slot.unit=session.unit(slot.route.unit);
        const bool inactive=!slot.route.adapter.target.format;
        if(inactive||slot.postponed)session.pause(slot.unit,inactive);
        slot.postponed=inactive;
    }
    changed=false;
}
bool Targets::acquire(uint32_t index,const render::Sample& sample){
    ensure(index<Frames&&!holding&&!changed&&sample.sequence,"Invalid target acquisition");
    page=index;
    acquired.clear();
    holding=true;
    try{
        for(auto& slot:slots){
            if(!slot.eligible||slot.postponed)continue;
            auto& a=slot.route.adapter;
            auto& point=slot.points[page];
            if(point){
                uint64_t reached{};
                auto result=point.query(device.dev,&reached);
                if(result==VK_NOT_READY&&a.optional)continue;
                if(result==VK_NOT_READY){finish(true);return false;}
                checkResult(result,"Check target page");
            }
            auto& out=slot.image;
            out={};
            out.version=sample.sequence;
            if(!a.ops->acquire(a.owner,page,a.optional,out)){
                if(a.optional)continue;
                finish(true);return false;
            }
            slot.receipt=uint32_t(acquired.size());
            acquired.push_back({slot.unit,{out.image,out.finalLayout,out.ready,out.complete,
                out.waitStages,a.synchronizedReuse}});
            validate(a,out,sample);
        }
    }catch(...){
        finish(true);
        throw;
    }
    return true;
}
std::span<render::Presentation> Targets::presentations(){
    ensure(holding,"No output group acquired");
    for(auto& slot:slots)if(slot.receipt!=UINT32_MAX){
        auto& a=slot.route.adapter;
        ensure(!a.ops->current||a.ops->current(a.owner,slot.image),"Changed acquired output");
    }
    return acquired;
}
std::span<render::Presentation> Targets::Rebind::review(const render::Connections& keys){
    ensure(targets.holding&&!ready&&units.empty(),"Target review requires an acquisition");
    images=targets.acquired;
    for(auto& slot:targets.slots){
        auto unit=keys.unit(slot.route.unit);
        units.push_back(unit);
        if(slot.receipt!=UINT32_MAX)images[slot.receipt].unit=unit;
    }
    ready=true;
    return images;
}
void Targets::Rebind::apply()noexcept{
    if(!ready)return;
    for(size_t i=0;i<units.size();++i)targets.slots[i].unit=units[i];
    targets.acquired.swap(images);
    ready=false;
}
const PredictedViews* Targets::projections()const{
    ensure(holding,"No predictions outside acquisition");
    for(auto& slot:slots)if(slot.receipt!=UINT32_MAX&&slot.image.projections)
        return &*slot.image.projections;
    return nullptr;
}
bool Targets::optional(render::Unit unit)const{
    for(auto& slot:slots)if(slot.unit==unit)return slot.route.adapter.optional;
    return false;
}
void Targets::finish(bool report){
    if(!holding)return;
    holding=false;
    std::exception_ptr first;
    for(auto& slot:slots)if(slot.receipt!=UINT32_MAX){
        auto& a=slot.route.adapter;
        auto& receipt=acquired[slot.receipt].accepted;
        if(receipt){
            auto point=slot.points[page]=receipt->point;
            a.ops->submitted(a.owner,{point,slot.image.version,receipt->slot});
        }else if(a.ops->abandon)try{
            checkResult(a.ops->abandon(a.owner),"Abandon output");
        }catch(...){if(!first)first=std::current_exception();}
    }
    for(auto& slot:slots)if(slot.receipt!=UINT32_MAX){
        auto& a=slot.route.adapter;
        auto& receipt=acquired[slot.receipt].accepted;
        slot.receipt=UINT32_MAX;
        slot.image={};
        if(receipt&&a.ops->present)try{a.ops->present(a.owner);}
        catch(...){if(!first)first=std::current_exception();}
    }
    acquired.clear();
    if(first&&report)std::rethrow_exception(first);
}
}
