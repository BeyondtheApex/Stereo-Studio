// The integration uses actual authored IR and GPU render passes. Mock XR and
// window endpoints are Vulkan images, never handed to a headset compositor.
#include "runtime/StudioSource.hpp"
#include "bridge/scene/SceneRenderer.hpp"
#include "QueueGate.hpp"
#include "contracts/generated/Gpu.hpp"
#include "runtime/Jobs.hpp"
#include "runtime/Program.hpp"
#include "runtime/ShaderBundle.hpp"
#include "runtime/World.hpp"
#include <glm/gtc/packing.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <functional>
#include <limits>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string_view>

namespace {
using namespace studio;
using wire::TargetKind;
using wire::TargetColor;
constexpr VkExtent2D extent{320,180};
constexpr uint32_t pixels=extent.width*extent.height;
constexpr uint32_t bytes=pixels*4;
constexpr auto fmt=VK_FORMAT_R8G8B8A8_UNORM;
constexpr auto usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
constexpr uint32_t order[]{0,1};
uint32_t width(const Device& device){
    return std::min({uint32_t(std::size(contract::gpu::SceneData{}.eyeVP)),device.maxMultiviewViewCount,32u});
}

template<class F>void rejects(const char* expected,F&& f){
    try{f();}
    catch(const std::exception& e){
        if(std::string_view(e.what()).find(expected)!=std::string_view::npos)return;
        throw;
    }
    throw std::runtime_error(std::string("Expected rejection for ")+expected);
}

struct Fixture {
    Device& device;
    fs::path root,cases;
    Jobs jobs{0};
    Character actor;
    CastMember cast[1]{{&actor,0}};
    Image headset,window;
    SceneRenderer renderer;
    Evaluation eval;
    std::array<Buffer,4> readback;
    std::array<OutputRead,4> reads;
    uint64_t version=1ull<<40;
    Fixture(Device& d,fs::path bin,fs::path inputs,bool mock)
        :device(d),root(bin),cases(inputs),renderer(d,extent,512){
        if(mock){
            OutputAdapter adapters[]={
                {{"projection",TargetKind::XR,extent,fmt,TargetColor::Display,2,usage,order}},
                {{"desktop",TargetKind::Window,extent,fmt,TargetColor::Display,1,usage}}};
            headset=device.image(extent,fmt,usage,2);
            window=device.image(extent,fmt,usage|VK_IMAGE_USAGE_SAMPLED_BIT);
            renderer.setOutputs(adapters);
        }
        Program::read(root/"authoring/studio.ir.json").init(eval);
        actor.load(root/"assets/characters/studio.glb");actor.update(eval.pose);
        renderer.load(cast,eval.scene,jobs);
        for(uint32_t i=0;i<reads.size();++i)reads[i]={i,&readback[i]};
    }
    void configure(std::string name){
        auto program=Program::read(cases/(name+".ir.json"));
        eval=Evaluation{};
        program.init(eval);
        ensure(bool(eval.graph.outputs),"Program discarded typed outputs");
        auto folder=root/"spv";
        if(!program.shaderModule().empty()){
            folder=cases/".studio"/"pipelines"/program.shaderModule();
            validateShaders(program.shaderInterface(),folder);
        }
        renderer.prepareShaders(folder,eval.graph);
        renderer.finishShaders(true);
    }
    void replace(wire::OutputPlan plan){
        eval.graph.outputs=std::make_shared<const wire::OutputPlan>(std::move(plan));
        renderer.prepareShaders(root/"spv",eval.graph);
        renderer.finishShaders(true);
    }
    const uint8_t* data(int i)const{return static_cast<const uint8_t*>(readback[i].mapped);}
    void invalidInputs(){
        auto correct=eval.graph.outputs;
        auto reject=[&](auto change,const char* reason){
            auto bad=std::make_shared<wire::OutputPlan>(*correct);
            change(*bad);eval.graph.outputs=bad;
            if(correct->pipelines==bad->pipelines&&correct->targets==bad->targets)
                rejects(reason,[&]{renderer.rebindOutputs(bad);});
            else ensure(!renderer.rebindOutputs(bad),"Rebound an incompatible producer or target");
            rejects(reason,[&]{renderer.prepareShaders(root/"spv",eval.graph);});
            renderer.finishShaders(false);
            eval.graph.outputs=correct;
        };
        reject([](auto& x){++x.version;},"unsupported output plan");
        reject([](auto& x){x.bindings[0].view="right";},"XR projection");
        reject([](auto& x){x.bindings.pop_back();},"missing destination layer");
        reject([](auto& x){x.bindings.push_back(x.bindings.back());},"conflicting");
        reject([](auto& x){x.bindings[0].targetLayer=2;},"out of bounds");
        reject([](auto& x){x.targets.front().format=wire::TargetFormat::Rgba16Float;},"incompatible");
        reject([](auto& x){x.pipelines[0].schedule=wire::RenderSchedule{
                   .clock=wire::RenderClock::Display,.snapshot=wire::SnapshotPolicy::Latest};},"current display");
        reject([](auto& x){x.pipelines[0].after=std::vector<std::string>{"tripod"};
                           x.pipelines[1].after=std::vector<std::string>{"head"};},"cycle");
    }
    RenderTiming render(float exposure=0,bool negatives=false,std::function<void()> submitted={}){
        eval.scene.look.exposure=exposure;
        DrawState state{&eval.scene,eval.scene.camera.views(16.f/9.f),&eval.graph};
        state.version=++version;state.sceneCamera=eval.scene.camera;
        PredictedViews predicted{state.views.vp,state.views.eye,state.views.nearPlane,state.views.farPlane,int64_t(version)};
        AcquiredOutput acquired[]={{&headset,version,predicted},{&window,version}};
        auto inputs=std::span<const AcquiredOutput>(acquired,headset.handle?2:0);
        ReadRequest request;request.version=version;
        request.outputs=std::span(reads).first(eval.graph.outputs->targets.size());
        uint32_t slot=uint32_t(version%Frames);
        ensure(renderer.begin(slot),"Could not acquire a headless frame");
        auto prepare=[&]{return renderer.prepare(slot,cast,state,inputs);};
        auto draw=[&](SceneRenderer::Prepared&& p){renderer.draw(std::move(p),{},request);};
        if(negatives){
            rejects("not acquired",[&]{renderer.prepare(slot,cast,state,inputs.first(1));});
            --acquired[0].version;
            rejects("Stale",[&]{prepare();});++acquired[0].version;
            acquired[0].projections->predictedTimeNs=0;
            rejects("projection sample",[&]{prepare();});acquired[0].projections=predicted;
            auto old=state.views.eye[0].x;
            state.views.eye[0].x=std::numeric_limits<float>::infinity();
            rejects("projection eye",[&]{prepare();});state.views.eye[0].x=old;
            auto unreadable=device.image(extent,fmt,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
            acquired[1].image=&unreadable;
            rejects("negotiated",[&]{prepare();});acquired[1].image=&window;
            acquired[1].image=&headset;
            rejects("Duplicate acquired image",[&]{prepare();});acquired[1].image=&window;
            acquired[1].finalLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            rejects("two binary signals",[&]{prepare();});
            acquired[1].finalLayout=VK_IMAGE_LAYOUT_GENERAL;
            rejects("Unsupported final output layout",[&]{prepare();});
            acquired[1].finalLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            acquired[0].finalLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            rejects("lacks sample usage",[&]{prepare();});
            acquired[0].finalLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            auto interrupted=prepare();
            auto save=std::move(window);
            rejects("target changed",[&]{draw(std::move(interrupted));});
            window=std::move(save);
            reads[1].destination=reads[0].destination;
            rejects("still in use",[&]{draw(prepare());});
            reads[1].destination=&readback[1];
        }
        auto token=prepare();
        if(negatives)rejects("during preparation",[&]{renderer.rebindOutputs(eval.graph.outputs);});
        draw(std::move(token));
        if(submitted)submitted();
        renderer.flush();
        if(negatives)ensure(window.layout==VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL&&
            headset.layout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,"Released in the wrong output layout");
        for(auto& read:request.outputs)read.destination->invalidate();
        auto timing=renderer.lastTiming();
        ensure(timing.attachmentBytes&&timing.overlapBytes>=timing.attachmentBytes,"Missing output allocation counts");
        return timing;
    }
    void checkDisplay(bool alternate,bool scaled=false){
        ensure(!std::memcmp(data(0),data(2),2*bytes),"XR eyes differ from producer layers");
        ensure(std::memcmp(data(0),data(0)+bytes,bytes),"Duplicate XR eye");
        if(scaled){
            ensure(std::memcmp(data(1),data(0),bytes),"Scaled camera fell back to mirror");return;
        }
        ensure(std::memcmp(data(0),data(3),bytes),"Independent camera equals left eye");
        ensure(!std::memcmp(data(1),data(alternate?3:0),bytes),"Desktop binding mismatch");
    }
};

#include "Materials.inl"

void algorithms(Device& device,const fs::path& root,const fs::path& inputs){
    Fixture test(device,root,inputs,false);
    auto load=[&](const char* method){
        test.configure(std::string("algorithm-")+method);
        test.renderer.resetHistory();
        const auto timing=test.render();
        ensure(timing.batches==3&&timing.views==5&&timing.routes.aliases==3&&
               !timing.routes.copies&&!timing.routes.blits&&timing.readbackBytes==5*bytes,
               "Unexpected per-algorithm output work");
        return timing;
    };
    auto pair=[&](int i){return std::vector<uint8_t>(test.data(i),test.data(i)+2*bytes);};
    auto mono=[&]{return std::vector<uint8_t>(test.data(2),test.data(2)+bytes);};
    auto base=load("base");
    auto standard=pair(0),tripod=mono();
    ensure(standard==pair(1)&&std::memcmp(standard.data(),tripod.data(),bytes),
           "Independent camera and duplicate stereo control disagree");
    test.renderer.resetHistory();test.render(-.08f);
    auto firstPair=pair(0),firstCamera=mono();
    test.render();
    auto temporal=pair(0),temporalCamera=mono();
    ensure(standard!=temporal&&tripod!=temporalCamera,"Ineffective history control");

    auto tone=load("tone");
    auto flat=pair(0),flatCamera=mono();
    ensure(flat==pair(1)&&flat!=standard&&flatCamera!=tripod&&tone.draws<base.draws,
           "Alternate graph did not change pixels and remove the shared shadow");
    const auto all=load("all");
    ensure(flat==pair(0)&&flat==pair(1)&&flatCamera==mono()&&all.draws==tone.draws,
           "Local-only shadowless algorithms inherited unwanted work");
    const auto reverse=load("second");
    ensure(flat==pair(0)&&standard==pair(1)&&flatCamera==mono()&&reverse.draws==base.draws,
           "A secondary shadow consumer did not get exactly one shared pass");

    load("base");
    test.renderer.resetHistory();test.render(-.08f);
    test.configure("algorithm-mixed");
    auto mixed=test.render();
    ensure(mixed.remappedBytes==3*bytes&&temporal==pair(0)&&flat==pair(1)&&temporalCamera==mono(),
           "Changing one algorithm lost another view or reused its own obsolete history");
    test.renderer.resetHistory();mixed=test.render();
    ensure(standard==pair(0)&&flat==pair(1)&&tripod==mono()&&mixed.draws==base.draws&&
           base.uploadBytes==mixed.uploadBytes&&base.attachmentBytes==mixed.attachmentBytes,
           "Local graph changed a sibling, repeated a shared upload or reallocated targets");

    auto stale=std::make_shared<wire::OutputPlan>(*test.eval.graph.outputs);
    stale->pipelines[1].nodes.reset();
    ensure(!test.renderer.rebindOutputs(stale),"Algorithm change treated as a route edit");
    GraphPlan incorrect=test.eval.graph;
    incorrect.outputs=stale;
    rejects("Pipeline nodes changed",[&]{test.renderer.prepareShaders(root/"spv",incorrect);});
    test.renderer.finishShaders(false);

    const auto path=inputs/"algorithm-mixed.ir.json";
    auto reject=[&](auto mutate,const char* reason){
        auto ir=StudioSource::readDocument(path);
        mutate(ir["outputs"]["pipelines"][1]["nodes"]);
        rejects(reason,[&]{(void)StudioSource::compile(path,std::move(ir));});
    };
    reject([](auto& nodes){nodes[2]["inputs"][0]="tone";},"cycle");
    reject([](auto& nodes){nodes[2]["inputs"][0]="other.pipeline";},"Undefined graph input");
    reject([](auto& nodes){nodes[2]["inputs"][0]="body";},"Connection type mismatch");
    reject([](auto& nodes){nodes[2]["kernel"]="foreign";},"Invalid graph node");
    reject([](auto& nodes){nodes[2]["op"]="filter";nodes[2]["kernel"]="missing";},"Unknown filter");
    test.renderer.resetHistory();test.render();
    ensure(standard==pair(0)&&flat==pair(1)&&tripod==mono(),"Rejected graph damaged the active renderer");
    Evaluation replacement{};
    Program::read(path).init(replacement);
    auto restored=load("base");
    test.renderer.resetHistory();
    {
        gpu::test::QueueGate gate(device);
        gate.hold();
        auto previous=test.render(-.08f,false,[&]{
            gate.afterSubmit();
            ensure(test.renderer.rebindAlgorithms(replacement.graph),"Compatible algorithm rebuilt pipelines");
            test.eval.graph=replacement.graph;
            gate.release();
        });
        ensure(restored.remappedBytes&&previous.remappedBytes==restored.remappedBytes,
               "Activation relabelled a pending history report");
        ensure(firstPair==pair(0)&&firstPair==pair(1)&&firstCamera==mono(),
               "An in-flight reader observed the next algorithm");
    }
    auto fast=test.render();
    ensure(!fast.remappedBytes&&fast.attachmentBytes==base.attachmentBytes&&fast.uploadBytes==base.uploadBytes&&
           temporal==pair(0)&&flat==pair(1)&&temporalCamera==mono(),"Fast algorithm changed a retained view");
    // A semantic no-op must keep the changed producer's own history, too.
    test.renderer.resetHistory();test.render(-.08f);test.render();
    auto temporalTone=pair(1);
    ensure(temporalTone!=flat,"Ineffective local history control");
    test.renderer.resetHistory();test.render(-.08f);
    auto alias=StudioSource::readDocument(path);
    auto& nodes=alias["outputs"]["pipelines"][1]["nodes"];
    nodes[2]["id"]="silver";
    nodes[3]["inputs"][0]="silver";
    StudioSource::compile(path,std::move(alias)).init(replacement);
    auto resized=std::make_shared<wire::OutputPlan>(*replacement.graph.outputs);
    resized->pipelines[2].width=extent.width/2;
    auto incompatible=replacement.graph;
    incompatible.outputs=resized;
    ensure(!test.renderer.rebindAlgorithms(incompatible),"A fused edit bypassed an attachment change");
    ensure(test.renderer.rebindAlgorithms(replacement.graph),"Equivalent local graph forced a rebuild");
    test.eval.graph=replacement.graph;
    test.render();
    ensure(temporal==pair(0)&&temporalTone==pair(1)&&temporalCamera==mono(),
           "Equivalent local graph invalidated a live history");
    rejects("Pipeline nodes changed",[&]{(void)test.renderer.rebindAlgorithms(incorrect);});
    Program::read(inputs/"algorithm-filter-one.ir.json").init(replacement);
    ensure(!test.renderer.rebindAlgorithms(replacement.graph),"New filters have no reserved scratch");
    test.renderer.resetHistory();test.render();
    ensure(standard==pair(0)&&flat==pair(1)&&tripod==mono(),"Failed rebind partially published an algorithm");

    // Existing five-pass authored shader DAG. Its reduced masks and full
    // resolution results should only be live on requesting batches.
    auto plain=load("filter-none");
    auto unfiltered=pair(0),unfilteredCamera=mono();
    auto complete=load("filter-all");
    auto reference=pair(1);
    ensure(reference!=unfiltered&&complete.filterDraws==15&&plain.filterDraws==0,"Ineffective filter controls");
    auto single=load("filter-one");
    ensure(pair(0)==unfiltered&&pair(1)==reference&&mono()==unfilteredCamera&&
           single.filterDraws==5&&single.draws==plain.draws+5&&
           plain.attachmentBytes<single.attachmentBytes&&single.attachmentBytes<complete.attachmentBytes&&
           plain.uploadBytes<single.uploadBytes&&single.uploadBytes<complete.uploadBytes,
           "An algorithm leaked passes, settings or temporary resources into another batch");
    const auto filterPath=inputs/"algorithm-filter-one.ir.json";
    auto filterEdit=StudioSource::readDocument(filterPath);
    for(auto& node:filterEdit["outputs"]["pipelines"][1]["nodes"])
        if(node.at("op")=="grade")node["op"]="monochrome";
    auto variant=StudioSource::compile(filterPath,std::move(filterEdit));
    variant.init(replacement);
    ensure(test.renderer.rebindAlgorithms(replacement.graph),"Unchanged filter DAG lost its scratch images");
    test.eval.graph=replacement.graph;
    test.renderer.resetHistory();
    auto updated=test.render();
    auto result=pair(1);
    ensure(result!=reference&&updated.filterDraws==single.filterDraws&&
           updated.attachmentBytes==single.attachmentBytes&&updated.uploadBytes==single.uploadBytes&&
           !updated.remappedBytes,"Filter storage changed during a fused edit");
    test.renderer.prepareShaders(inputs/".studio"/"pipelines"/variant.shaderModule(),test.eval.graph);
    test.renderer.finishShaders(true);test.renderer.resetHistory();test.render();
    ensure(result==pair(1)&&pair(0)==unfiltered&&mono()==unfilteredCamera,"Fresh filter build differs from fast edit");
    std::printf("algorithm_inflight=1 preserved_history=3 scratch_reused=1\n");
    std::printf("localized_filters=%u/%u attachment_bytes=%llu/%llu/%llu uploads=%llu/%llu/%llu\n",
                single.filterDraws,complete.filterDraws,
                (unsigned long long)plain.attachmentBytes,(unsigned long long)single.attachmentBytes,
                (unsigned long long)complete.attachmentBytes,(unsigned long long)plain.uploadBytes,
                (unsigned long long)single.uploadBytes,(unsigned long long)complete.uploadBytes);
    std::printf("algorithm_views=%u batches=%u draws=%u shadowless=%u upload=%llu history_kept=%llu fail_closed=6\n",
                mixed.views,mixed.batches,mixed.draws,all.draws,
                (unsigned long long)mixed.uploadBytes,(unsigned long long)mixed.remappedBytes);
}

void liveRoutes(Fixture& test,const RenderTiming& first){
    auto& renderer=test.renderer;
    const auto mirror=test.eval.graph.outputs;
    Evaluation next{};
    Program::read(test.cases/"tripod.ir.json").init(next);
    const auto tripod=next.graph.outputs;
    auto publish=[&](std::shared_ptr<const wire::OutputPlan> plan){
        ensure(renderer.rebindOutputs(plan),"A binding-only switch rebuilt render resources");
        test.eval.graph.outputs=std::move(plan);
    };
    renderer.prepareShaders(test.root/"spv",test.eval.graph);
    rejects("during preparation",[&]{renderer.rebindOutputs(tripod);});
    renderer.finishShaders(false);

    // Hold a real reader on the device queue. Rebinding must complete before
    // the external acquire is released. Each request retains its original bytes.
    {
        studio::gpu::test::QueueGate gate(test.device);
        gate.hold();
        auto prior=test.render(0,false,[&]{
            gate.afterSubmit();
            // Claim the same images with an otherwise valid newer frame.
            // A distinct slot or logical version does not retire the reader.
            auto& eval=test.eval;
            DrawState state{&eval.scene,eval.scene.camera.views(16.f/9.f),&eval.graph};
            state.version=test.version+1;state.sceneCamera=eval.scene.camera;
            PredictedViews eyes{state.views.vp,state.views.eye,state.views.nearPlane,
                                state.views.farPlane,int64_t(state.version)};
            AcquiredOutput again[]={{&test.headset,state.version,eyes},{&test.window,state.version}};
            uint32_t slot=uint32_t(state.version%Frames);
            ensure(renderer.begin(slot),"Cannot prepare another slot");
            rejects("in-flight frame",[&]{renderer.prepare(slot,test.cast,state,again);});
            publish(tripod);
            gate.release();
        });
        test.checkDisplay(false);
        ensure(prior.frame>first.frame&&!prior.remappedBytes,"Retired route used new activation metadata");
    }
    auto current=test.render();
    test.checkDisplay(true);
    ensure(current.draws==first.draws&&current.batches==first.batches&&current.views==first.views&&
           current.uploadBytes==first.uploadBytes&&current.attachmentBytes==first.attachmentBytes&&
           current.overlapBytes==first.overlapBytes&&!current.remappedBytes,
           "Binding-only change replaced active resources");

    // Refuse an invalid plan and a late target that changes from alias to
    // attachment. Neither may partially publish earlier desktop routes.
    auto invalid=std::make_shared<wire::OutputPlan>(*mirror);
    invalid->bindings.push_back(invalid->bindings.back());
    rejects("conflicting",[&]{renderer.rebindOutputs(invalid);});
    auto different=std::make_shared<wire::OutputPlan>(*mirror);
    for(auto& b:different->bindings)if(b.target=="pair")b.conversion=wire::ImageConversion::Present;
    ensure(!renderer.rebindOutputs(different),"A new attachment needs a render set");
    test.render();test.checkDisplay(true);

    // Composite two different physical batches in a single window, preserving
    // the unscaled source pixels on both sides of an odd split.
    auto slices=std::make_shared<wire::OutputPlan>(*mirror);
    constexpr uint32_t split=127;
    auto& a=slices->bindings.back();
    ensure(a.target=="desktop","Unexpected desktop test binding");
    a.sourceRegion=a.targetRegion=wire::PixelRegion{0,0,split,extent.height};
    auto b=tripod->bindings.back();
    b.sourceRegion=b.targetRegion=wire::PixelRegion{split,0,extent.width-split,extent.height};
    slices->bindings.push_back(b);
    publish(slices);
    auto combined=test.render();
    ensure(combined.routes.draws==3&&combined.routes.drawPasses==2&&combined.batches==first.batches,
           "Composite routes did not share their producers");
    for(uint32_t y=0;y<extent.height;++y){
        auto p=y*extent.width*4;
        ensure(!std::memcmp(test.data(1)+p,test.data(0)+p,split*4),"Left source crop mismatch");
        p+=split*4;
        ensure(!std::memcmp(test.data(1)+p,test.data(3)+p,(extent.width-split)*4),"Right source crop mismatch");
    }
    publish(mirror);
    test.render();test.checkDisplay(false);
    std::printf("inflight_route=1 composite_split=%u prior_history_copy=0\n",split);
}

void projection(Device& device,const fs::path& root,const fs::path& inputs){
    Fixture test(device,root,inputs,true);
    test.configure("mirror");
    test.invalidInputs();
    auto first=test.render(0,true);
    test.checkDisplay(false);
    ensure(first.batches==2&&first.views==3&&first.readbackBytes==6*bytes,"Unexpected mirror workload");
    ensure(first.routes.aliases==2&&first.routes.draws==2&&first.routes.drawPasses==2&&
           !first.routes.copies&&!first.routes.blits,"Unexpected XR or camera conversion");
    liveRoutes(test,first);
    test.configure("tripod");
    auto alt=test.render();
    test.checkDisplay(true);
    ensure(first.draws==alt.draws&&first.uploadBytes==alt.uploadBytes&&alt.remappedBytes==3*bytes,
           "Rebinding changed production work or dropped history");

    // A small exposure step is visible in the temporal blend. Reordering
    // physical lanes must preserve both prior images exactly by logical id.
    test.renderer.resetHistory();
    test.render(-.08f);test.render();
    std::vector<uint8_t> reference(test.data(0),test.data(0)+2*bytes);
    test.renderer.resetHistory();test.render();
    ensure(std::memcmp(reference.data(),test.data(0),2*bytes),"History control has no measurable effect");
    test.renderer.resetHistory();test.render(-.08f);
    test.configure("reorder");
    auto moved=test.render();
    test.checkDisplay(false);
    ensure(moved.remappedBytes==3*bytes&&!std::memcmp(reference.data(),test.data(0),2*bytes),
           "Logical eye history crossed after physical reordering");
    struct Case {const char* file;uint32_t views,batches,aliases,copies;bool alternate,scaled;};
    for(auto c:{Case{"reversed",3,2,1,2,false,false},Case{"split",3,3,1,2,false,false},
                Case{"odd",5,width(device)>=3?3u:4u,0,3,true,false},Case{"different",3,2,2,0,true,true}}){
        test.configure(c.file);
        auto t=test.render();
        test.checkDisplay(c.alternate,c.scaled);
        bool ordered=std::string_view(c.file)=="split"||std::string_view(c.file)=="odd";
        ensure(t.phases==(ordered?2u:1u),"Pipeline predecessor phase missing");
        ensure(t.views==c.views&&t.batches==c.batches&&t.routes.aliases==c.aliases&&
               t.routes.copies==c.copies,"Wrong batch or transfer counts");
        ensure(t.readbackBytes==5*bytes+(c.scaled?192*108*4:bytes),"Wrong target read size");
        std::printf("case=%s views=%u batches=%u draws=%u aliases=%llu copies=%llu allocated=%llu overlap=%llu gpu_ms=%.4f\n",
            c.file,t.views,t.batches,t.draws,(unsigned long long)t.routes.aliases,(unsigned long long)t.routes.copies,
            (unsigned long long)t.attachmentBytes,(unsigned long long)t.overlapBytes,t.total);
    }
    std::printf("temporal_reorder_bytes=%llu monitor_rebind_exact=1\n",(unsigned long long)moved.remappedBytes);
}

void mixedHistory(Device& device,const fs::path& root,const fs::path& inputs,bool legacy){
    Fixture test(device,root,inputs,true);
    test.configure("mirror");
    test.render(-.08f);test.render();
    std::vector<uint8_t> warm(test.data(0),test.data(0)+2*bytes);
    test.renderer.resetHistory();test.render();
    std::vector<uint8_t> cold(test.data(0),test.data(0)+2*bytes);
    for(uint32_t eye=0;eye<2;++eye)ensure(std::memcmp(warm.data()+eye*bytes,cold.data()+eye*bytes,bytes),
                                         "Temporal control is not sensitive on both eyes");
    auto original=*test.eval.graph.outputs;
    for(bool twice:{false,true}){
        test.replace(original);
        test.renderer.resetHistory();
        test.render(-.08f);
        auto next=original;
        // Keep the left eye, insert a fresh right eye in lane zero,
        // then optionally split the pair before presenting either lane.
        auto& head=next.pipelines.front();
        head.views[1].name="inserted";
        head.grouping=wire::ViewGrouping::Strict;
        head.groups=std::vector<wire::ViewGroup>{{{"inserted","left"}}};
        for(auto& b:next.bindings)if(b.pipeline==head.name&&b.view=="right")b.view="inserted";
        test.replace(next);
        if(twice){
            head.grouping=wire::ViewGrouping::Disabled;
            head.groups.reset();
            test.replace(next);
        }
        auto changed=test.render();
        test.checkDisplay(false);
        ensure(changed.remappedBytes==2*bytes,"Partial history did not retain exactly left and tripod");
        // A frozen scalar-only shader must disable the first blend for the
        // mixed batch. Split batches still recover the retained eye.
        auto& left=legacy&&!twice?cold:warm;
        ensure(!std::memcmp(left.data(),test.data(0),bytes),"Incorrect retained left history");
        ensure(!std::memcmp(cold.data()+bytes,test.data(0)+bytes,bytes),"A new right eye used stale history");
    }
    // A named authored camera with changed parameters has a new projection.
    auto camera=*test.eval.graph.outputs;
    camera.pipelines[1].views[0].camera->yaw+=.2f;
    test.replace(std::move(camera));
    auto changed=test.render();
    ensure(changed.remappedBytes==2*bytes,"Changed fixed camera kept unrelated history");
    std::vector<uint8_t> replacement(test.data(3),test.data(3)+bytes);
    test.renderer.resetHistory();test.render();
    ensure(!std::memcmp(replacement.data(),test.data(3),bytes),"Camera replacement used old temporal data");
    std::printf("partial_history_bytes=%llu inserted_clear=1 chained_reload=1 camera_reset=1\n",
                (unsigned long long)changed.remappedBytes);
}

void verifyArray(Fixture& test){
    constexpr uint32_t count=7;
    auto plan=*test.eval.graph.outputs; // Extend the existing mono camera workload.
    auto& pipeline=plan.pipelines.at(0);
    auto& target=plan.targets.at(0);
    target.layers=count;
    auto camera=pipeline.views.at(0);
    auto binding=plan.bindings.at(0);
    pipeline.views.clear();
    plan.bindings.clear();
    pipeline.grouping=wire::ViewGrouping::Disabled;
    for(uint32_t i=0;i<count;++i){
        camera.camera->yaw=-.4f+.15f*i;
        camera.name="camera_"+std::to_string(i);
        binding.view=camera.name;binding.targetLayer=i;
        pipeline.views.push_back(camera);
        plan.bindings.push_back(binding);
    }
    test.replace(plan);
    test.renderer.resetHistory();
    auto singles=test.render();
    ensure(singles.batches==count&&singles.routes.copies==count,"Expected one copy per mono camera");
    std::vector<uint8_t> reference(test.data(0),test.data(0)+count*bytes);
    for(uint32_t i=1;i<count;++i)
        ensure(std::memcmp(reference.data(),reference.data()+i*bytes,bytes),"Missing camera diversity");

    const auto capacity=width(test.device);
    pipeline.grouping=wire::ViewGrouping::Auto;
    for(auto& b:plan.bindings)b.conversion=wire::ImageConversion::Present;
    test.replace(plan);
    test.renderer.resetHistory();
    auto automatic=test.render();
    ensure(automatic.views==count&&automatic.batches==(count+capacity-1)/capacity&&
           automatic.routes.draws==count,"Unexpected physical camera grouping");
    ensure(!std::memcmp(reference.data(),test.data(0),count*bytes),"View array differs from solo camera output");

    test.renderer.resetHistory();test.render(-.08f);test.render();
    std::vector<uint8_t> warm(test.data(0),test.data(0)+count*bytes);
    test.renderer.resetHistory();test.render(-.08f);
    pipeline.grouping=wire::ViewGrouping::Strict;
    pipeline.groups.emplace();
    for(uint32_t i=0;i<count;++i){
        if(!(i%capacity))pipeline.groups->emplace_back();
        pipeline.groups->back().views.push_back(pipeline.views[count-1-i].name);
    }
    test.replace(plan);
    auto reverse=test.render();
    ensure(reverse.remappedBytes==count*bytes,"Incorrect layer history byte count");
    ensure(!std::memcmp(warm.data(),test.data(0),count*bytes),"Reordered camera histories diverged");
    std::printf("layer_count=%u shader_device_width=%u disabled_batches=%u auto_batches=%u "
                "reversed_history_bytes=%llu passes=%llu\n",count,capacity,singles.batches,automatic.batches,
                (unsigned long long)reverse.remappedBytes,(unsigned long long)reverse.routes.drawPasses);
}

void shutterReload(Device& device,const fs::path& root,const fs::path& inputs,const fs::path& output){
    Capture camera({.directory=output,.mode=CaptureMode::Exact});
    Fixture test(device,root,inputs,false);
    auto& player=test.renderer;
    auto& scene=test.eval.scene;
    player.prepareShaders(root/"spv",test.eval.graph);
    player.finishShaders(true);
    player.setCapture(&camera);
    for(uint32_t n=0;n<3;++n){
        const bool depth=n!=1;
        player.prepareExposure(root/"spv",depth);
        auto frame=std::make_shared<CaptureFrame>();
        frame->id=n;frame->version=++test.version;frame->timeSeconds=n*.1;
        frame->outputs={.exr=depth,.dng=false,.preview=!depth};
        DrawState state{&scene,scene.camera.views(16.f/9.f),&test.eval.graph};
        state.version=frame->version;state.sceneCamera=scene.camera;
        ReadRequest request{};
        request.version=state.version;request.depth=depth;
        request.exposure.push_back({0,1.f,true,true,frame});
        // Reuse the exact same frame slot and capture sink across pass changes.
        ensure(player.begin(0),"Could not begin exposure frame");
        auto prepared=player.prepare(0,test.cast,state,{});
        player.draw(std::move(prepared),{},request);
        player.flush();
        const uint64_t expected=2ull*pixels*(depth?12:8);
        ensure(player.lastTiming().readbackBytes==expected,"Unexpected exposure traffic");
    }
    player.setCapture(nullptr);
    camera.finish();
    const auto stats=camera.stats();
    ensure(stats.written==3&&!stats.failed&&!stats.invalid&&!stats.dropped,"Lost exposure after pipeline switch");
}
void offscreen(Device& device,const fs::path& root,const fs::path& inputs){
    Fixture test(device,root,inputs,false);
    test.configure("mono");
    std::exception_ptr failure;
    uint64_t identity{};
    gpu::test::QueueGate gate(device);
    gate.hold();
    auto mono=test.render(0,false,[&]{
        gate.afterSubmit();
        std::swap(test.readback[0],test.readback[3]);
        try{
            identity=test.readback[3].identity;
            ensure(identity,"Output has no physical allocation");
            auto& eval=test.eval;
            DrawState state{&eval.scene,eval.scene.camera.views(16.f/9.f),&eval.graph};
            state.version=test.version+1;state.sceneCamera=eval.scene.camera;
            const uint32_t slot=uint32_t(state.version%Frames);
            ensure(test.renderer.begin(slot),"Cannot prepare another output slot");
            auto next=test.renderer.prepare(slot,test.cast,state,{});
            // The second entry is deliberately invalid so even a broken first
            // reservation cannot submit conflicting writes to the pending buffer.
            OutputRead changed[]={{0,&test.readback[3]},{UINT32_MAX,&test.readback[2]}};
            ReadRequest request;
            request.version=state.version;
            request.outputs=changed;
            rejects("readback buffer still in use",[&]{
                test.renderer.draw(std::move(next),{},request);
            });
        }catch(...){failure=std::current_exception();}
        std::swap(test.readback[0],test.readback[3]);
        gate.release();
    });
    if(failure)std::rethrow_exception(failure);
    test.render(0,false,[&]{
        // A different producer was submitted after the renderer. Flushing
        // this renderer must observe only its own retired frame point.
        gpu::test::QueueGate later(device);
        later.hold();
        test.renderer.flush();
        later.afterSubmit();
        later.release();
    });
    ensure(test.readback[0].identity==identity,"Retired destination was replaced");
    ensure(mono.views==1&&mono.batches==1&&mono.routes.aliases==1&&mono.readbackBytes==bytes,"Mono target");
    verifyArray(test);
    test.configure("sensor");
    auto sensor=test.render();
    ensure(sensor.views==1&&sensor.routes.aliases==2&&sensor.readbackBytes==3*bytes&&!sensor.routes.draws&&
           !sensor.remappedBytes,"Linear and depth target accounting");
    auto depth=reinterpret_cast<const float*>(test.data(1));
    bool hit=false;
    for(size_t i=0;i<pixels;++i){
        ensure(depth[i]>=0&&depth[i]<=1,"Invalid depth payload");
        hit|=depth[i]<1;
    }
    ensure(hit&&std::any_of(test.data(0),test.data(0)+bytes*2,[](auto b){return b!=0;}),"Empty sensor outputs");
    test.configure("native");
    auto native=test.render();
    ensure(native.views==2&&native.batches==1&&native.routes.aliases==1&&!native.routes.copies,
           "Native stereo did not reuse its source array");
}
}
int main(int argc,char** argv)try{
    const bool legacy=argc==4&&std::string_view(argv[3])=="--legacy-develop";
    const bool local=argc==4&&std::string_view(argv[3])=="--algorithms";
    const bool samples=argc==4&&std::string_view(argv[3])=="--materials";
    const bool shutter=argc==5&&std::string_view(argv[3])=="--shutter-reload";
    if(argc!=3&&!legacy&&!local&&!shutter&&!samples)throw std::runtime_error("Pass content and case directories");
    studio::Device device;
    device.init({},true,UINT32_MAX,14);
    if(shutter)shutterReload(device,argv[1],argv[2],argv[4]);
    else if(samples)materials(device,argv[1],argv[2]);
    else if(local)algorithms(device,argv[1],argv[2]);
    else{
        projection(device,argv[1],argv[2]);
        mixedHistory(device,argv[1],argv[2],legacy);
        offscreen(device,argv[1],argv[2]);
    }
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Output validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Output integration: %s\n",e.what());return 1;
}
