#include "../physics/Download.hpp"
#include <glm/geometric.hpp>
#include <glm/common.hpp>
#include <array>

namespace {
using namespace studio_test;

constexpr glm::vec2 pad{-.135f,.63f};
constexpr glm::vec2 cup{.296f,.477f};
constexpr float top=.76f;
constexpr float trayBase=.008f;
constexpr float shell=.084f;
constexpr float rim=.128f;

PhysicsConfig world(bool soft,bool profiling) {
    PhysicsConfig cfg;
    cfg.enableProfiling=profiling;
    cfg.enablePad=soft;
    cfg.enableFluid=!soft;
    cfg.tableTop=top;
    cfg.tableCenter={.04f,.55f};
    cfg.tableHalfExtent={.69f,.37f};
    cfg.padCenter=pad;
    cfg.fluidCenter=cup;
    cfg.enableHand=false;
    return cfg;
}

enum class Shape { Default, Ball, Box };
const char* label(Shape s) {return s==Shape::Default ? "default" : s==Shape::Ball ? "sphere" : "box";}
float radius(Shape s) {return s==Shape::Default ? .065f : .012f;}
void setup(PhysicsConfig& cfg,Shape shape,glm::vec3 pos,bool rotate) {
    cfg.enableProp=shape==Shape::Default;
    if (cfg.enableProp) cfg.propStart=pos;
    else {
        SceneBody b;
        b.id=301;
        b.mass=.04f;
        b.shape=shape==Shape::Ball ? BodyShape::Sphere : BodyShape::Box;
        b.position=pos;
        b.radius=radius(shape);
        b.halfExtents={.012f,.012f,.016f};
        if (rotate) {
            b.rotation={0.f,std::sin(.20f),0.f,std::cos(.20f)};
            b.halfExtents={.033f,.027f,.038f};
        }
        cfg.bodies={b};
    }
}

bool drop(Physics& p,Download& copy,Shape shape,bool profile,FILE* csv) {
    auto cfg=world(true,profile);
    const auto id=shape==Shape::Default ? propBody : 301u;
    const float half=shape==Shape::Box ? .027f : radius(shape);
    setup(cfg,shape,{pad.x,top+.15f+half,pad.y},true);
    p.reset(cfg);
    auto rest=copy.get(p.state().dynamics);
    check(rest.size()==143,"unexpected pad resolution");
    check(std::abs(rest[0].x-(pad.x-.12f))<1e-5f &&
          std::abs(rest[0].z-(pad.y-.10f))<1e-5f &&
          std::abs(rest[0].y-(top+.065f))<1e-5f,"pad placement ignored");
    float overlap=0,limit=100,finalGap=0,depression=0,lowest=100,sink=0;
    auto center=(rest.size()-1)/2;
    float lowAtRest=100,highAtRest=-100,speedAtRest=0,travel=0;
    for (uint32_t i=1;i<=108;i++) {
        auto sample=p.step({cfg.handStart,false,i%3});
        auto state=p.bodyState(id).value();
        auto data=copy.get(sample.dynamics);
        const auto vertex=data[center];
        float extent=half;
        if (shape==Shape::Box) {
            const auto q=state.rotation;
            const auto projected=glm::vec3{2*(q.x*q.y+q.w*q.z),1-2*(q.x*q.x+q.z*q.z),2*(q.y*q.z-q.w*q.x)};
            extent=glm::dot(glm::abs(projected),cfg.bodies.front().halfExtents);
        }
        float bottom=state.position.y-extent;
        finalGap=bottom-vertex.y;
        sink=top+.043f-bottom;
        if (i>84) {
            lowAtRest=std::min(lowAtRest,vertex.y);
            highAtRest=std::max(highAtRest,vertex.y);
            speedAtRest=std::max(speedAtRest,std::abs(state.linearVelocity.y));
            travel+=sink/24.f;
        }
        overlap=std::max(overlap,-finalGap);
        lowest=std::min(lowest,vertex.y);
        limit=std::min(limit,bottom);
        depression=top+.065f-vertex.y;
        if (csv) std::fprintf(csv,"drop,%s,pad,%u,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f\n",label(shape),i,
            state.position.x,state.position.y,state.position.z,state.linearVelocity.x,state.linearVelocity.y,
            bottom,vertex.y,finalGap);
        check(sample.contacts.valid,"pad contact stream unavailable");
    }
    auto m=p.metrics();
    // Static compression if the backing carried the entire weight. Its
    // unloaded top is 43 mm above the desk.
    const auto expected=(shape==Shape::Default ? .18f : .04f)*9.81f/125.f;
    const float jitter=highAtRest-lowAtRest;
#ifdef STUDIO_NATIVE_FEM_CONTACTS
    // The membrane now shares the load. The spring-only prediction is an
    // upper bound. Require a measurable reduction plus a quiet final hold.
    const bool supported=travel>0 && travel<expected-.00010f && jitter<.001f && speedAtRest<.02f;
#else
    const bool supported=std::abs(travel-expected)<.001f;
#endif
    bool ok=limit>=top+trayBase && lowest>=top+trayBase && std::abs(finalGap)<.004f &&
            overlap<.012f && supported && depression>.023f;
    std::printf("test=drop shape=%s min_bottom=%.5f min_center=%.5f peak_overlap=%.5f final_gap=%.5f depression=%.5f travel=%.5f spring_only=%.5f jitter=%.6f vy_max=%.5f result=%s\n",
                label(shape),limit,lowest,overlap,finalGap,depression,travel,expected,jitter,speedAtRest,ok?"ok":"FAIL");
    check(!m.errors && !m.warnings,"SDK errors during pad test");
    return ok;
}

bool impact(Physics& p,Download& copy,bool soft,Shape shape,bool profile,FILE* csv) {
    auto cfg=world(soft,profile);
    const auto id=shape==Shape::Default ? propBody : 301u;
    const auto center=soft ? cfg.padCenter : cfg.fluidCenter;
    const float extent=soft ? rim : shell;
    const auto r=radius(shape);
    const float offset=extent+r+(shape==Shape::Default ? .055f : .106f);
    setup(cfg,shape,{center.x-offset,top+r+.0002f,center.y},false);
    p.reset(cfg);
    auto initial=copy.get(p.state().dynamics);
    if (!soft) {
        glm::vec2 mean{};
        for (auto& a:initial) mean+=glm::vec2(a.x,a.z);
        mean/=initial.size();
        check(glm::length(mean-cup)<.004f,"vessel location ignored");
    }
    // A small custom shape advances farther than its own diameter in one
    // tick. The larger default sphere is pushed against the wall instead.
    const BodyLoad load{id,{shape==Shape::Default ? 4.f : 6.f*.04f/cfg.fixedDt,0,0},{}};
    float closest=100.f,peakSpeed=0;
    uint32_t crossed=0;
    std::vector<double> times;
    for (uint32_t i=1;i<=64;i++) {
        const bool active=shape==Shape::Default ? i<33 : i==1;
        const auto forces=active ? std::span(&load,1u) : std::span<const BodyLoad>{};
        auto sample=p.step({cfg.handStart,false,i%3,UINT32_MAX,0,forces});
        auto state=p.bodyState(id).value();
        const auto dist=center.x-state.position.x;
        const auto gap=dist-extent-r;
        closest=std::min(closest,gap);
        peakSpeed=std::max(peakSpeed,state.linearVelocity.x);
        if (dist<extent-.009f) ++crossed;
        if (csv) std::fprintf(csv,"impact,%s,%s,%u,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f\n",label(shape),soft?"pad":"cup",i,
            state.position.x,state.position.y,state.position.z,state.linearVelocity.x,state.linearVelocity.y,
            dist,extent,gap);
        auto m=p.metrics();
        times.push_back(m.lastStepMs);
        check(sample.contacts.valid,"wall contact stream unavailable");
    }
    auto m=p.metrics();
    bool ok=!crossed && peakSpeed>.15f && closest<.012f && closest>-.008f;
    std::printf("test=impact target=%s shape=%s min_gap=%.5f peak_speed=%.4f crossed=%u p50_ms=%.4f p95_ms=%.4f result=%s\n",
                soft?"pad":"cup",label(shape),closest,peakSpeed,crossed,quantile(times,.5),quantile(times,.95),ok?"ok":"FAIL");
    check(!m.errors && !m.warnings,"SDK errors during collision test");
    return ok;
}
} // namespace

int main(int argc,char** argv) {
    setvbuf(stdout,nullptr,_IONBF,0);
    bool validation=false,profile=false,testDrop=true,testImpact=true;
    FILE* csv=nullptr;
    try {
        for (int i=1;i<argc;i++) {
            if (!std::strcmp(argv[i],"--validation")) validation=true;
            else if (!std::strcmp(argv[i],"--profile")) profile=true;
            else if (!std::strcmp(argv[i],"--impact")) testDrop=false;
            else if (!std::strcmp(argv[i],"--drop")) testImpact=false;
            else if (!std::strcmp(argv[i],"--csv") && i+1<argc) {
                check(fopen_s(&csv,argv[++i],"wb")==0,"cannot open CSV");
                std::fprintf(csv,"action,shape,target,tick,x,y,z,vx,vy,bottom_or_distance,center_or_extent,gap\n");
            } else throw std::runtime_error("unknown option");
        }
        check(testDrop||testImpact,"no scenarios requested");
        unsigned failures=0;
        {
            TestDevice device;
            device.init(validation);
            Download copy(device.borrowed);
            copy.init();
            Physics p(device.borrowed);
            for (auto shape:{Shape::Default,Shape::Box,Shape::Ball}) {
                if (testDrop) failures+=!drop(p,copy,shape,profile,csv);
                if (testImpact) for (bool soft:{false,true}) failures+=!impact(p,copy,soft,shape,profile,csv);
            }
        }
        std::printf("validation_errors=%u validation_warnings=%u failures=%u\n",
            validationErrors.load(),validationWarnings.load(),failures);
        check(!validationErrors && !validationWarnings,"validation errors or warnings");
        check(!failures,"collider regression");
        if (csv) fclose(csv);
        return 0;
    } catch(const std::exception& error) {
        std::fprintf(stderr,"FAIL: %s\n",error.what());
        if (csv) fclose(csv);
        return 1;
    }
}
