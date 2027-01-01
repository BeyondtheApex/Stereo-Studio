#include "runtime/Contact.hpp"
#include "character/SurfaceAudit.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace studio;
using glm::vec3;
using Clock=std::chrono::steady_clock;

void expect(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
template<class E,class F>
void reject(F&& fn){try{fn();}catch(const E&){return;}throw std::runtime_error("invalid pressure request accepted");}

struct Check {
    std::span<const uint32_t> ids;
    std::vector<glm::uvec3> topology;
    std::vector<vec3> base,final;
    SurfaceAudit audit;
    float minimum=1,peak=0,change=0;
    int active=0,sparse=0,full=0;
    explicit Check(const Character& actor,const PressureProbe& probe):ids(probe.vertices()),
        topology(actor.handTriangles(false)),base(ids.size()),final(ids.size()){
        std::vector<uint32_t> map(actor.vertices().size(),~0u);
        for(uint32_t i=0;i<ids.size();++i){
            expect(map.at(ids[i])==~0u,"duplicate hand mask");
            map[ids[i]]=i;
        }
        for(auto& face:topology)for(int j=0;j<3;++j)face[j]=map.at(face[j]);
        audit.bind(topology,ids.size());
    }
    void verify(const Character& actor,const PressureResult& result,vec3 center,float radius){
        if(result.path==PressurePath::Sparse)++sparse;
        if(result.path==PressurePath::Full)++full;
        if(!result.packet.active())return;
        ++active;
        for(size_t i=0;i<ids.size();++i){
            base[i]=actor.surfacePoint(ids[i]);
            const auto v=applyPressure({base[i],{0,1,0},{1,0,0}},result.packet);
            final[i]=v.position;
            expect(std::abs(glm::dot(v.normal,v.tangent))<.00002f&&
                   std::abs(glm::length(v.normal)-1)<.000002f&&
                   std::abs(glm::length(v.tangent)-1)<.000002f,"invalid pressure tangent frame");
            peak=std::max(peak,glm::distance(base[i],final[i]));
        }
        // No reduction. Test every triangle after the CPU equivalent of the shader.
        audit.refit(final);
        const auto contact=audit.sphere(center,radius);
        minimum=std::min(minimum,float(contact.gap));
        if(contact.crossings)std::cerr<<"crossing at check "<<active<<" triangle="<<contact.triangleA
            <<" gap_mm="<<contact.gap*1000<<" predicted_mm="<<result.finalGap*1000<<'\n';
        expect(contact.gap>0&&contact.crossings==0,"pressure cut into the held prop");
        change=std::max(change,std::abs(float(contact.gap)-result.finalGap));
        for(auto f:topology){
            const auto a=glm::cross(base[f.y]-base[f.x],base[f.z]-base[f.x]);
            const auto b=glm::cross(final[f.y]-final[f.x],final[f.z]-final[f.x]);
            if(glm::dot(a,a)>1.e-18f)expect(glm::dot(a,b)>0,"pressure reversed a face");
        }
    }
};
void run(Character& model,float radius){
    auto actor=model.instance();
    Animation clips;
    Evaluation eval;
    auto& cfg=eval.scene.physics;
    cfg.enableTable=cfg.enablePad=false;
    cfg.propRadius=radius;
    cfg.fixedDt=1.f/120.f;
    PressureProbe probe,untrained;
    ContactHand hand;
    hand.calibrate(actor,cfg);
    expect(!probe.ready()&&probe.vertices().empty(),"disabled pressure allocated a mask");
    const auto palm=actor.rightHand();
    const auto start=Clock::now();
    ContactHand::preparePressure(probe,actor,cfg);
    const double bind=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    expect(actor.rightHand()==palm&&probe.ready(),"pressure training wrote the published pose");
    untrained.bind(model,false,radius);untrained.seal();
    expect(untrained.ready()&&untrained.sparseVertices()==0,"empty training not supported");
    reject<std::logic_error>([&]{probe.observe(actor,{});});
    PhysicsState state{};
    state.grabbed=true;state.grabbedId=propBody;
    expect(hand.pressure(actor,probe,state,cfg).path==PressurePath::Idle,"pressure bypassed the grip spring");
    Check audit(actor,probe);
    double us=0,fullUs=0;
    constexpr int samples=104;
    std::cout<<"radius="<<radius<<" bind_ms="<<bind<<" mask="<<probe.vertices().size()
             <<" sparse_vertices="<<probe.sparseVertices()<<" sparse_triangles="<<probe.sparseTriangles()<<'\n';
    auto pose=[&](float u,float height,bool directed){
        const vec3 center={-.226f+.093f*std::sin(u),1.15f+.096f*std::sin(2*u+.55f),.327f+.057f*std::cos(u)};
        const vec3 normal=glm::normalize(vec3(.10f*std::cos(2*u),1,.11f*std::sin(u-.25f)));
        state.prop.position=center;
        state.hand.position=center+normal*(radius+.042f);
        for(int step=0;step<4;++step)hand.advance(state,cfg,nullptr);
        auto& p=eval.pose;
        p={};p.time=.5f;p.height=height;
        p.rightTarget=state.hand.position;p.rightWeight=1;
        p.rightElbowTarget={-.44f,.98f,-.025f};p.rightElbowWeight=.5f+.23f*std::sin(u);
        if(directed){
            p.rightRotation=glm::angleAxis(u,vec3(0,1,0));
            p.rightRotationWeight=1;
        }
        hand.solve(actor,clips,eval,state,nullptr,!directed);
        return center;
    };
    for(int i=0;i<samples;++i){
        auto center=pose(float(i)*6.283185307f/(samples-1),1.72f,false);
        const auto a=Clock::now();
        auto hit=hand.pressure(actor,probe,state,cfg);
        const auto b=Clock::now();
        auto exact=probe.sample(actor,{center,radius,hit.packet.profile.y,.00138f,false,true});
        const auto c=Clock::now();
        us+=std::chrono::duration<double,std::micro>(b-a).count();
        fullUs+=std::chrono::duration<double,std::micro>(c-b).count();
        audit.verify(actor,hit,center,radius);
        if(hit.packet.active()){
            expect(exact.fallback==PressureFallback::Requested&&exact.packet.active(),"full hand rejected sparse contact");
            expect(std::abs(hit.packet.law.y-exact.packet.law.y)<.000005f,"sparse guard diverged from full contact");
        }
    }
    std::cout<<"samples="<<samples<<" active="<<audit.active<<" sparse="<<audit.sparse
        <<" full="<<audit.full<<" probe_us="<<us/samples<<" exact_us="<<fullUs/samples
        <<" minimum_mm="<<audit.minimum*1000<<" peak_mm="<<audit.peak*1000
        <<" discrepancy_mm="<<audit.change*1000<<'\n';
    expect(audit.active>=samples-1&&audit.peak>.0005f,"contact deformation did not activate");
    expect(audit.sparse>samples*3/4&&probe.sparseVertices()<probe.vertices().size()/4,"reduced pressure set ineffective");
    expect(audit.change<.000005f&&audit.peak<.0014f,"contact pressure exceeded safe range");
    const auto center=state.prop.position;
    PressureProbe narrow;
    narrow.bind(model,false,radius);
    for(int i=0;i<3;++i)narrow.observe(actor,center);
    narrow.seal();
    // Deliberately train a very narrow set, then move the prop slightly
    // away. Marginal contact must trigger a whole-hand verification even
    // if the coarse finger orientation and pose range still look valid.
    const auto axis=glm::normalize(center-actor.rightHand());
    bool coverage=false;
    for(float delta:{.00025f,.00032f,.00045f,.0007f,.0012f,.002f,.0035f,.0055f,.007f,-.0003f,-.0015f,-.0045f}){
        const auto shifted=center+axis*delta;
        auto guarded=narrow.sample(actor,{shifted,radius,1});
        if(guarded.fallback!=PressureFallback::Coverage)continue;
        expect(guarded.path==PressurePath::Full&&guarded.vertices==narrow.vertices().size(),
               "coverage fallback did not inspect the complete hand");
        std::cout<<"coverage_shift_mm="<<delta*1000<<" inspected="<<guarded.triangles<<'\n';
        audit.verify(actor,guarded,shifted,radius);coverage=true;break;
    }
    expect(coverage,"narrow calibration missed the full-hand fallback");
    SurfaceAudit corrected;
    corrected.bind(actor,LimbSection::Hand,false);
    auto half=hand.pressure(actor,probe,state,cfg,false,.5f);
    expect(half.packet.active()&&std::abs(half.packet.profile.y-.5f)<.000001f,"strength did not attenuate fixed contact");
    audit.verify(actor,half,center,radius);
    corrected.refit(actor,probe,half.packet);
    const auto exactGap=audit.audit.sphere(center,radius).gap;
    expect(std::abs(corrected.sphere(center,radius).gap-exactGap)<.0000001,"surface audit omitted pressure");
    const auto left=actor.handTriangles(true).at(0).x;
    auto isolated=half.packet;
    isolated.sphere=glm::vec4(actor.surfacePoint(left)+vec3(0,radius+.0007f,0),radius);
    expect(probe.point(actor,left,isolated)==actor.surfacePoint(left),"pressure reached other hand");
    expect(hand.pressure(actor,probe,state,cfg,false,0).path==PressurePath::Idle,"zero strength issued pressure");
    reject<std::invalid_argument>([&]{(void)hand.pressure(actor,probe,state,cfg,false,1.1f);});
    PressureInput request{center,radius,1};
    auto result=untrained.sample(actor,request);
    expect(result.fallback==PressureFallback::Uncalibrated&&result.path==PressurePath::Full,"untrained path");
    audit.verify(actor,result,center,radius);
    request.radius=radius-.00012f;
    result=probe.sample(actor,request);
    expect(result.fallback==PressureFallback::Radius&&result.path==PressurePath::Full,"radius change not detected");
    audit.verify(actor,result,center,request.radius);
    request.radius=radius;
    request.preload=.00185f;
    result=probe.sample(actor,request);
    expect(result.fallback==PressureFallback::Load&&result.path==PressurePath::Full,"higher pressure used sparse set");
    audit.verify(actor,result,center,radius);
    request.preload=.003f;
    auto skipped=probe.sample(actor,request);
    expect(skipped.fallback==PressureFallback::Unsafe&&!skipped.packet.active(),"unsupported pressure applied");
    request.preload=.00138f;
    request.amount=0;
    expect(probe.sample(actor,request).path==PressurePath::Idle,"zero load ran solver");
    request.amount=-1;
    reject<std::invalid_argument>([&]{(void)probe.sample(actor,request);});
    request.amount=1;
    request.center.x=std::numeric_limits<float>::infinity();
    reject<std::invalid_argument>([&]{(void)probe.sample(actor,request);});
    request.center=center;
    const auto idle=applyPressure({palm,{1,0,0},{0,0,1}},skipped.packet);
    expect(idle.position==palm&&idle.normal==vec3(1,0,0)&&idle.tangent==vec3(0,0,1),"inactive packet changed frame");
    request.center+=vec3(0,.35f,.15f);
    result=probe.sample(actor,request);
    expect(!result.packet.active()&&result.path==PressurePath::Full,"detached prop deformed skin");
    for(float height:{1.66f,1.78f}){
        auto point=pose(.7f,height,false);
        auto scaled=hand.pressure(actor,probe,state,cfg);
        expect(scaled.path==PressurePath::Full&&scaled.fallback==PressureFallback::Scale,"wrong scale used calibration");
        audit.verify(actor,scaled,point,radius);
    }
    const int before=audit.active;
    for(int step=0;step<12;++step){
        auto point=pose(float(step)*.5235987756f,1.72f,true);
        auto rotated=hand.pressure(actor,probe,state,cfg,true);
        expect(rotated.path==PressurePath::Full&&rotated.fallback==PressureFallback::Directed,
               "explicit wrist pose used calibration");
        audit.verify(actor,rotated,point,radius);
    }
    expect(audit.active>before,"controller fallback always disabled pressure");
    std::cout<<"controller_active="<<audit.active-before<<" fallback_minimum_mm="<<audit.minimum*1000<<'\n';
    auto disabled=[&]{return hand.pressure(actor,probe,state,cfg).path==PressurePath::Idle;};
    state.grabbed=false;expect(disabled(),"release kept pressure");
    state.grabbed=true;state.grabbedId=noBody;expect(disabled(),"unrelated object used sphere data");
    state.grabbedId=propBody;state.output=PhysicsOutput::DeviceOnly;expect(disabled(),"device-only output read on CPU");
    state.output=PhysicsOutput::Interactive;cfg.enableProp=false;
    expect(disabled(),"disabled object updated pressure");
    ContactHand::preparePressure(probe,actor,cfg);
    expect(!probe.ready()&&probe.vertices().empty(),"disabled prop retained pressure data");
    cfg.enableProp=true;cfg.enableHand=false;
    ContactHand::preparePressure(probe,actor,cfg);
    expect(!probe.ready(),"disabled hand retained pressure data");
}
}
int main(int argc,char** argv)try{
    expect(argc==2,"asset directory required");
    PressureProbe stale;
    for(auto name:{"studio.glb","companion.glb"}){
        Character actor;
        actor.load(std::filesystem::path(argv[1])/name);
        std::cout<<name<<'\n';
        if(stale.ready())reject<std::invalid_argument>([&]{(void)stale.sample(actor,{{},.065f,1});});
        stale.bind(actor,true,.065f);stale.seal();
        expect(stale.ready(),"left hand unavailable");
        for(float radius:{.065f,.1f})run(actor,radius);
    }
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
