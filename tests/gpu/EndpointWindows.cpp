// Use the actual TS output plan, one fixed simulation and the production
// renderer. The extra instrumentation observes accepted submissions only.
#define SDL_MAIN_HANDLED
#include "Window.hpp"
#include "host/Outputs.hpp"
#include "runtime/Session.hpp"
#include <chrono>
#include <cstdio>
#include <thread>

namespace {
using namespace studio;
using gpu::test::Window;
constexpr VkExtent2D size{320,180};
constexpr size_t bytes=size.width*size.height*4;

template<unsigned Index>
struct Observe {
    inline static OutputReceipt receipt{};
    inline static unsigned accepted{},presented{};
    inline static bool interrupt{},unavailable{};
    inline static decltype(OutputOps::acquire) acquire{};
    static OutputAdapter attach(Present& display,std::string_view name,Present::Wait mode){
        auto item=host::windowOutput(display,name,mode);
        static OutputOps ops=*item.ops;
        acquire=item.ops->acquire;
        ops.acquire=[](void* ptr,uint32_t slot,bool optional,AcquiredOutput& target){
            if(std::exchange(unavailable,false))return false;
            return acquire(ptr,slot,optional,target);
        };
        ops.submitted=[](void* ptr,OutputReceipt token)noexcept{
            ++accepted;
            receipt=token;
            static_cast<Present*>(ptr)->submitted(token.point);
        };
        ops.present=[](void* ptr){
            static_cast<Present*>(ptr)->show();
            ++presented;
            if(std::exchange(interrupt,false))throw std::runtime_error("Injected handoff failure");
        };
        item.ops=&ops;
        return item;
    }
};
using Main=Observe<0>;
using Auxiliary=Observe<1>;

void rejects(const char* expected,auto operation){
    try{operation();}
    catch(const std::exception& error){
        if(std::string_view(error.what()).find(expected)!=std::string_view::npos)return;
        throw;
    }
    throw std::runtime_error(std::string("Expected rejection: ")+expected);
}

void test(Device& d,Window& screen,std::optional<Window>& other,const fs::path& bin,const fs::path& cases){
    Present primary(d,screen.window);
    std::optional<Present> extra(std::in_place,d,other->window);
    std::array<Present*,2> windows{&primary,&*extra};
    d.init(host::bootstrap(windows),true,UINT32_MAX,14);
    primary.vsync=extra->vsync=false;
    ensure(primary.resize()&&extra->resize(),"Missing hidden windows");
    Options o;
    o.validate=o.noCapture=true;
    o.parallel=false;
    o.simulation=wire::SimulationMode::Fixed;
    o.rate=o.fps=120;
    o.app=bin;o.spv=bin/"spv";o.ir=cases/"window-pair.ir.json";o.extent=size;o.shadow=256;
    Jobs jobs(0);
    std::array<Buffer,3> evidence;
    Buffer auxiliary;
    std::array<OutputRead,4> reads{{{0,&evidence[0]},{1,&evidence[1]},{2,&evidence[2]},{3,&auxiliary}}};
    SceneRenderer renderer(d,size,o.shadow);
    auto main=Main::attach(primary,"desktop",Present::Wait::Required);
    auto second=Auxiliary::attach(*extra,"auxiliary",Present::Wait::Optional);
    rejects("Duplicate output owner",[&]{renderer.setOutputs({main,main});});
    auto duplicate=second;
    duplicate.target.name=main.target.name;
    rejects("distinct output names",[&]{renderer.setOutputs({main,duplicate});});
    duplicate.target.name={};
    rejects("distinct output names",[&]{renderer.setOutputs({main,duplicate});});
    renderer.setOutputs({main,second});
    Session s(d,renderer,o,jobs);
    ensure(s.stream&&s.fixedWorld&&!s.realtime,"Expected a fixed, device-backed world");
    const auto world=s.activeWorld,epoch=s.epoch;
    const auto original=s.eval.graph;
    ensure(original.outputs&&original.outputs->targets.size()==4,"Expected the two-window program");
    auto install=[&](GraphPlan plan){
        renderer.prepareShaders(o.spv,plan);
        renderer.finishShaders(true);
        s.eval.graph=std::move(plan);
    };
    auto fixed=std::make_shared<wire::OutputPlan>(*original.outputs);
    fixed->targets.back().width=size.width;
    fixed->targets.back().height=size.height;
    auto pinned=original;
    pinned.outputs=fixed;

    // Lose a previously acquired surface both before and after preparation.
    // The image wrapper has been destroyed: check current() before dereferencing.
    ensure(renderer.begin(0)&&extra->acquisition,"Missing independent startup acquisitions");
    DrawState stale{&s.eval.scene,s.eval.scene.camera.views(16.f/9.f),&s.eval.graph};
    stale.version=epoch<<40;
    auto token=renderer.prepare(0,s.cast.members,stale);
    extra->clear();
    ReadRequest lost;
    lost.version=stale.version;
    rejects("no longer matches",[&]{renderer.draw(std::move(token),{},lost);});
    rejects("changed before preparation",[&]{renderer.prepare(0,s.cast.members,stale);});

    unsigned frames{},paired{},skipped{},retired{},checked{},recoveries{};
    renderer.setTimingSink([&](const RenderTiming& timing){
        ensure(timing.frame==retired++&&timing.views==3&&timing.batches==2,"Duplicate producer or lost retirement");
    });
    auto display=[&](bool disabled=false,bool denyRead=false,bool fail=false){
        const uint32_t slot=frames%Frames;
        ensure(renderer.begin(slot)&&primary.acquisition,"An optional output blocked the primary");
        const bool active=extra&&extra->acquisition;
        if(disabled)ensure(!active,"An unavailable endpoint consumed an image");
        if(!frames)rejects("between frames",[&]{renderer.detachOutput(1);});
        Inputs input;
        const double t=input.desktop.timestamp=double(frames)/o.rate;
        FrameCost costs;
        auto measure=s.pipeline.begin(frames,&costs);
        measure.sampleSeconds=measure.displaySeconds=t;measure.presentation=frames;
        auto draw=s.frame(StepWindow::sample(t,o.rate),input,measure,16.f/9.f,nullptr);
        const uint64_t version=(epoch<<40)|frames;
        ensure(s.activeWorld==world&&s.epoch==epoch&&draw.version==version&&measure.tick==frames&&
               s.shown.tick==frames&&s.fixedWorld->completedTick()==frames&&draw.simulation&&
               draw.simulation->state.tick==frames,"Outputs advanced different worlds or ticks");
        const auto prior=d.latest();
        ReadRequest request;
        request.version=version;
        if(denyRead){
            request.outputs=reads;
            rejects("unavailable output",[&]{renderer.draw(slot,s.cast.members,draw,{},request);});
            ensure(d.latest()==prior&&primary.acquisition,"An invalid read consumed the display");
        }
        request.outputs=std::span(reads).first(active?4:3);
        auto submit=[&]{s.submit(measure,{},input,{slot,draw,{},request});};
        if(fail){
            ensure(active,"No second handoff to verify");
            Main::interrupt=true;
            rejects("Injected handoff failure",submit);
        }else submit();
        const auto& token=Main::receipt;
        ensure(d.latest()==prior+1&&token.point.value==d.latest()&&token.version==version&&
               token.slot==slot&&Main::accepted==frames+1&&Main::presented==Main::accepted,
               "One frame did not use exactly one accepted submission");
        if(active){
            const auto& otherToken=Auxiliary::receipt;
            ensure(otherToken.version==version&&otherToken.slot==slot&&otherToken.point.value==token.point.value&&
                   otherToken.point.timeline==token.point.timeline,"Divergent completion receipts");
            ++paired;
        }else ++skipped;
        ensure(Auxiliary::accepted==paired&&Auxiliary::presented==paired,"Missed or repeated handoff");
        renderer.flush();
        auto timing=renderer.lastTiming();
        const size_t extraBytes=active?size_t(extra->size.width)*extra->size.height*4:0;
        ensure(retired==++frames&&timing.routes.aliases==2&&timing.routes.draws==1+unsigned(active)&&
               timing.readbackBytes==4*bytes+extraBytes,"Inactive outputs still recorded work");
        gpu::test::pixels(primary.format,size,evidence,false);
        ++checked;
        if(active&&gpu::outputs::same(extra->size,size)){
            std::swap(evidence[2],auxiliary);
            gpu::test::pixels(extra->format,size,evidence,true);
            std::swap(evidence[2],auxiliary);
            ++checked;
        }
        return active;
    };
    auto resume=[&]{
        for(unsigned i=0;i<8;++i)if(display()){++recoveries;return;}
        throw std::runtime_error("Optional window did not recover");
    };
    resume();
    const auto stable=primary.swap;
    for(unsigned i=0;i<9;++i)display();
    Auxiliary::unavailable=true;
    display(true);
    extra->changed(0,0);extra->invalidateSurface();
    display(true,true);display(true);
    extra->changed(size.width,size.height);
    resume();
    // A failed size negotiation must not replace a pinned attachment.
    install(pinned);
    auto old=extra->swap;
    auto resize=[&](int w,int h){
        auto extent=other->resize(w,h);
        extra->changed(int(extent.width),int(extent.height));
    };
    resize(384,216);
    display(true);display(true);
    ensure(extra->swap==old&&extra->dirty,"Rejected resize replaced a live output");
    install(original);
    resume();
    ensure(extra->size.width==384,"Reload did not restore an optional route");
    resize(size.width,size.height);
    resume();
    Evaluation one{};
    Program::read(cases/"window-left.ir.json").init(one);
    install(one.graph);
    display(true);
    install(original);
    resume();
    display(false,false,true);
    // Closing is endpoint-local. Keep submitting while pending presentation
    // pages are polled. Destroy both the adapter and the actual SDL window.
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(!renderer.detachOutput(1)){
        ensure(std::chrono::steady_clock::now()<deadline,"Optional retirement stalled");
        display(true);
        std::this_thread::yield();
    }
    extra.reset();other.reset();
    display(true,true);
    install(original);
    display(true);
    ensure(primary.swap==stable&&d.failedSubmissions.pending()==0&&paired>=5&&skipped>=6&&
           (SDL_GetWindowFlags(screen.window)&SDL_WINDOW_HIDDEN),"Independent output lifetime failed");
    const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(!renderer.detachOutput(0)){
        ensure(std::chrono::steady_clock::now()<limit,"Required retirement stalled");
        std::this_thread::yield();
    }
    ensure(renderer.detachOutput(0),"Repeated detach");
    std::printf("renderer_windows=2 frames=%u paired=%u skipped=%u checked=%u retired=%u recoveries=%u "
                "world=%llu ticks=%llu detached=1 error_handoff=1\n",frames,paired,skipped,checked,retired,
                recoveries,(unsigned long long)world,(unsigned long long)s.shown.tick);
}
}
int main(int argc,char** argv)try{
    ensure(argc==3,"Expected player and TS case directories");
    Window main;
    std::optional<Window> second(std::in_place);
    Device device;
    test(device,main,second,argv[1],argv[2]);
    device.destroy();
    ensure(!device.validationErrors&&!device.validationWarnings,"Renderer endpoint validation diagnostics");
    return 0;
}catch(const std::exception& error){
    std::fprintf(stderr,"Renderer endpoints: %s\n",error.what());
    return 1;
}
