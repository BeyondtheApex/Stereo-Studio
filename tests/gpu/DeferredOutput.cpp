// This independent consumer intentionally stalls while the existing studio
// continues rendering. A second read of the same target is a test oracle only.
#include "bridge/scene/SceneRenderer.hpp"
#include "runtime/Jobs.hpp"
#include "runtime/Program.hpp"
#include "capture/Capture.hpp"
#include "QueueGate.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>

namespace {
using namespace studio;
constexpr VkExtent2D extent{320,180};
constexpr uint64_t bytes=uint64_t(extent.width)*extent.height*8;
constexpr uint64_t version(uint64_t frame){return (1ull<<40)+frame;}
constexpr auto options=CaptureOutputs{};
struct Reference {
    uint64_t frame{};
    Buffer pixels;
    CaptureFrame metadata(){
        pixels.invalidate();
        CaptureFrame result;
        result.id=frame;result.version=version(frame);result.timeSeconds=double(frame)/90;
        result.width=extent.width;result.height=extent.height;result.layers=1;result.eye=CaptureEye::Mono;
        result.outputs=options;
        result.rgba={static_cast<const uint16_t*>(pixels.mapped),size_t(bytes/2)};
        return result;
    }
};

void run(Device& d,const fs::path& root,const fs::path& cases,const fs::path& out,bool checkRelease){
    Capture delayed({.directory=out/"delayed",.queueDepth=8});
    Capture tight({.directory=out/"tight",.queueDepth=1});
    Capture switched({.directory=out/"switched",.queueDepth=8});
    Capture matching({.directory=out/"matching",.mode=CaptureMode::Exact});
    Capture oracle({.directory=out/"oracle",.mode=CaptureMode::Exact});
    Capture withdrawn({.directory=out/"withdrawn",.queueDepth=8});
    Capture ready({.directory=out/"ready",.queueDepth=8});
    Capture paused({.directory=out/"paused",.queueDepth=8});
    Jobs jobs{0};
    Character actor;
    CastMember cast[]={{&actor,0}};
    Evaluation eval;
    Program program=Program::read(cases/"encoder.ir.json");
    program.init(eval);
    actor.load(root/"assets/characters/studio.glb");actor.update(eval.pose);
    std::array<Reference,3> reference{{{0},{3},{4}}};
    Reference changed{10};
    std::array<Reference,2> rotated{{{20},{22}}};
    SceneRenderer renderer(d,extent,256);
    renderer.load(cast,eval.scene,jobs);
    auto install=[&]{
        renderer.prepareShaders(root/"spv",eval.graph);
        renderer.finishShaders(true);
    };
    install();
    ensure(renderer.captureShape(false).layers==1,"Incorrect negotiated camera");
    renderer.setCapture(&delayed);
    renderer.pauseOutput(true);
    auto encoder=[&]{
        const auto& targets=eval.graph.outputs->targets;
        const auto target=std::ranges::find(targets,wire::TargetKind::Encoder,&wire::OutputTarget::kind);
        ensure(target!=targets.end(),"Missing studio encoder");
        return uint32_t(target-targets.begin());
    };
    uint32_t index=encoder();
    auto render=[&](uint32_t i,bool requestPhoto=true){
        uint32_t slot=i%Frames;
        ensure(renderer.begin(slot),"No display slot");
        program.evaluate(float(i)/90,eval);
        actor.update(eval.pose);
        DrawState state{&eval.scene,eval.scene.camera.views(16.f/9.f),&eval.graph};
        state.version=version(i);state.sceneCamera=eval.scene.camera;
        ReadRequest request;
        request.id=i;request.version=version(i);request.seconds=double(i)/90;request.options=options;
        request.photo=requestPhoto&&(i<=5||i>=13);
        OutputRead comparison{index,nullptr};
        for(auto& item:reference)if(i==item.frame)comparison.destination=&item.pixels;
        for(auto& item:rotated)if(i==item.frame)comparison.destination=&item.pixels;
        if(i==changed.frame)comparison.destination=&changed.pixels;
        if(comparison.destination)request.outputs={&comparison,1};
        renderer.draw(slot,cast,state,{},request);
    };
    if(checkRelease){
        renderer.pauseOutput(false);
        renderer.setCapture(nullptr);
        auto event=Program::read(cases/"camera-event.ir.json");
        Evaluation next;
        event.init(next);
        auto routes=std::make_shared<wire::OutputPlan>(*next.graph.outputs);
        eval.graph.outputs=routes;
        index=encoder();
        auto primary=routes->targets[index];
        auto it=std::ranges::find(routes->bindings,primary.name,&wire::OutputBinding::target);
        ensure(it!=routes->bindings.end(),"Missing camera binding");
        const auto base=*it;
        auto lens=std::ranges::find(routes->pipelines,base.pipeline,&wire::RenderPipeline::name);
        ensure(lens!=routes->pipelines.end()&&lens->views.size()==1,"Expected one tripod");
        lens->grouping=wire::ViewGrouping::Disabled;
        lens->samples=4u;
        lens->outputs.push_back({"z",wire::ImageStage::Depth});
        auto side=lens->views.front();
        ensure(side.camera.has_value(),"Expected an independent camera");
        side.name="side";side.camera->yaw=-.3f;
        lens->views.push_back(side);
        auto add=[&](std::string name,bool distance,bool crop,bool lateral){
            auto target=primary;
            auto binding=base;
            binding.target=target.name=name;
            if(distance)binding.depth="z";
            if(lateral)binding.view=side.name;
            if(crop){
                target.width=extent.width/2;target.height=extent.height/2;
                binding.conversion=wire::ImageConversion::Scale;
            }
            routes->targets.push_back(target);routes->bindings.push_back(binding);
        };
        add("side-z",true,false,true);
        add("last",false,false,false);
        add("reduced-z",true,true,false);
        install();
        renderer.snapshotBudget(1,192ull<<20);
        Capture* writers[]{&ready,&withdrawn,&paused,&tight};
        renderer.setCaptures(writers);
        for(uint32_t i=1;i<4;++i)renderer.pauseOutput(true,i);
        auto step=[&](uint32_t i,bool photo=false){
            render(i,photo);renderer.flush();
            return renderer.snapshotBudget();
        };
        auto start=step(28,true);
        ensure(start.live==1&&start.joined==3&&start.reserved&&!start.rejected,
               "Failed to retain the union of two physical batches");
        auto first=step(29);
        auto draws=renderer.lastTiming().draws;
        ensure(first.live==1&&first.deliveries==1&&first.drawn==1&&ready.stats().accepted==1&&
               first.reserved<start.reserved,"A paused reader prevented raster retirement");
        auto drop=[&](uint32_t frame,uint32_t stream){
            ensure(renderer.cancelOutput(version(frame),stream)&&!renderer.cancelOutput(version(frame),stream),
                   "A cancelled branch remained live");
            return renderer.snapshotBudget().reserved;
        };
        auto central=drop(28,1);
        ensure(first.reserved>=central+bytes+bytes/2,"Cancelled batch still owns color and depth");
        auto color=drop(28,3);
        ensure(central>=color+bytes/2+3*bytes/8&&color>=bytes&&color<2*bytes,
               "Orphaned depth or conversion budget after last depth reader");
        renderer.pauseOutput(false,2);
        auto end=step(30);
        ensure(!end.live&&!end.reserved&&end.drawn==1&&end.deliveries==2&&end.cancelled==2&&
               end.submissions==2&&end.stages==4,"Shared color did not retire after its last read");
        // Repeat with both cancellations before raster. Keep the original
        // shared shadow and draw only the batch still covered by readers.
        renderer.pauseOutput(true,2);
        step(31,true);drop(31,1);drop(31,3);
        auto partial=step(32);
        ensure(partial.live==1&&partial.reserved==color&&renderer.lastTiming().draws<draws,
               "An abandoned batch was rasterized before a paused reader");
        renderer.pauseOutput(false,2);
        end=step(33);
        ensure(!end.live&&!end.reserved&&end.drawn==2&&end.deliveries==4&&end.cancelled==4&&
               end.joined==6&&end.submissions==4&&end.stages==8,"Leaked partially withdrawn job");
        renderer.setCaptures({});
        ready.finish();withdrawn.finish();paused.finish();tight.finish();
        ensure(ready.stats().written==2&&paused.stats().written==2&&!withdrawn.stats().written&&
               !tight.stats().written,"Incorrect cancellation delivery");
        std::cout<<"withdraw batches="<<first.reserved<<" central="<<central<<" color="<<color
                 <<" cancelled="<<end.cancelled<<" deliveries="<<end.deliveries<<'\n';
        return;
    }
    {
        gpu::test::QueueGate gate(d);
        gate.hold();
        render(0);
        gate.afterSubmit();
        ensure(renderer.outputStats().heldBytes==bytes,"Missing in-flight camera read");
        gate.release();
    }
    render(1);
    ensure(renderer.cancelOutput(version(1))&&!renderer.cancelOutput(version(1))&&
           renderer.outputStats().heldBytes==2*bytes,"Premature reuse of cancelled GPU work");
    for(uint32_t i=2;i<=8;++i)render(i);
    auto q=renderer.outputStats();
    ensure(q.pending==4&&q.heldBytes==4*bytes&&q.rejected==1&&!q.accepted,
           "Paused camera ignored the fixed readback budget");
    ensure(renderer.cancelOutput(version(2))&&renderer.outputStats().heldBytes==3*bytes,
           "Retired cancellation did not release storage");
    // No stored job may consult its original pipeline, targets or actors.
    auto next=std::make_shared<wire::OutputPlan>(*eval.graph.outputs);
    for(auto& b:next->bindings)if(b.target=="record"){b.pipeline="head";b.view="left";}
    eval.graph.outputs=std::move(next);
    install();
    render(9);render(10);
    ensure(renderer.outputStats().pending==3&&!delayed.stats().accepted,
           "Output reconfiguration changed paused work");
    renderer.pauseOutput(false);
    render(11);
    ensure(renderer.outputStats().accepted==1,"Foreground handoff exceeded its budget");
    renderer.pauseOutput(true);
    render(12);
    renderer.flush();
    q=renderer.outputStats();
    ensure(q.submitted==5&&q.accepted==3&&q.cancelled==2&&q.rejected==1&&!q.pending&&!q.heldBytes&&
           q.peakHeldBytes==4*bytes&&q.maxLagFrames>=11,"Incorrect retirement or shutdown accounting");
    renderer.setCapture(nullptr);
    delayed.finish();
    ensure(delayed.stats().written==3&&delayed.stats().dropped==1,"Wrong number of saved shutter samples");
    // A cancelled tail must retain the later drop range even when no
    // successful job survives to carry that metadata across shutdown.
    renderer.setCapture(&tight);
    for(uint32_t i=13;i<=16;++i)render(i);
    ensure(renderer.cancelOutput(version(13))&&!renderer.outputStats().heldBytes,
           "Cancelled tail retained a snapshot");
    renderer.setCapture(nullptr);
    tight.finish();
    ensure(tight.stats().dropped==3&&tight.stats().skippedReadbacks==3&&!tight.stats().accepted,
           "Lost dropped samples when cancelling their predecessor");
    // Replace a paused scheduled camera with a new policy, retaining gaps
    // both before the first surviving exposure and after its queued copy.
    auto mode=[&](const char* name){
        auto source=Program::read(cases/name);
        Evaluation next;
        source.init(next);
        eval.graph.outputs=next.graph.outputs;
        index=encoder();
        install();
    };
    renderer.snapshotBudget(1,128ull<<20);
    renderer.setCapture(&switched);
    mode("camera-progressive.ir.json");
    {
        gpu::test::QueueGate gate(d);
        gate.hold();
        render(17);render(18);render(19);
        gate.afterSubmit();
        ensure(renderer.cancelOutput(version(17))&&!renderer.cancelOutput(version(17))&&
               renderer.snapshotBudget().reserved,"Dispatched shutter released before its fence");
        gate.release();
    }
    render(20);render(21);
    auto scheduled=renderer.snapshotBudget();
    ensure(scheduled.cancelled==1&&scheduled.rejected==3&&scheduled.captured==2&&
           scheduled.live==1&&!scheduled.submissions,"Unexpected scheduled camera pressure");
    mode("camera-event.ir.json");
    ensure(renderer.snapshotBudget().live==1&&!switched.stats().accepted,
           "Changing the next policy forced a paused result");
    mode("camera-only.ir.json");
    scheduled=renderer.snapshotBudget();
    ensure(!scheduled.live&&!scheduled.reserved&&scheduled.drawn==1&&scheduled.tailSubmissions==1&&
           switched.stats().accepted==1,"Immediate policy overtook an outstanding frozen result");
    render(22);
    renderer.setCapture(nullptr);
    switched.finish();
    ensure(switched.stats().written==2&&switched.stats().dropped==3,"Lost rejection across policy changes");
    for(auto& shot:rotated)
        ensure(matching.submit(shot.metadata())==CaptureResult::Accepted,"Rotated reference rejected");
    matching.finish();
    for(auto& shot:reference)
        ensure(oracle.submit(shot.metadata())==CaptureResult::Accepted,"Reference image rejected");
    oracle.finish();
    changed.pixels.invalidate();
    ensure(oracle.stats().written==3&&std::memcmp(reference[0].pixels.mapped,changed.pixels.mapped,bytes),
           "The shutter and changed source did not produce distinct pixels");
    // Bind one delayed result to three file consumers. The reservation
    // fits exactly one snapshot. A paused output cannot block a peer, and
    // cancelling a reader must not cancel the shared camera.
    mode("camera-event.ir.json");
    auto routes=std::make_shared<wire::OutputPlan>(*eval.graph.outputs);
    for(auto name:{"writer-b","writer-c"}){
        auto target=routes->targets[index];
        auto source=std::ranges::find(routes->bindings,target.name,&wire::OutputBinding::target);
        ensure(source!=routes->bindings.end(),"Missing writer source");
        auto binding=*source;
        binding.target=target.name=name;
        routes->targets.push_back(target);routes->bindings.push_back(binding);
    }
    eval.graph.outputs=routes;
    install();
    const auto initial=renderer.snapshotBudget();
    Capture* writers[]{&withdrawn,&ready,&paused};
    renderer.setCaptures(writers);
    renderer.pauseOutput(true,2);
    {
        gpu::test::QueueGate gate(d);
        gate.hold();
        render(23);render(24);
        gate.afterSubmit();
        auto frozen=renderer.snapshotBudget();
        ensure(frozen.captured==initial.captured+1&&frozen.joined==initial.joined+2&&
               frozen.rejected==initial.rejected+3&&frozen.live==1&&frozen.reserved<=frozen.limit,
               "Shared shutter consumed duplicate storage or lost rejections");
        ensure(renderer.cancelOutput(version(23),0)&&!renderer.cancelOutput(version(23),0)&&
               renderer.snapshotBudget().live==1,"Withdrawing one reader released a live producer");
        gate.release();
    }
    renderer.flush();
    render(25,false);renderer.flush();
    auto shared=renderer.snapshotBudget();
    ensure(shared.live==1&&shared.drawn==initial.drawn+1&&shared.deliveries==initial.deliveries+1&&
           ready.stats().accepted==1&&!paused.stats().accepted&&!withdrawn.stats().accepted,
           "Paused reader prevented a ready peer from taking its image");
    render(26,false);renderer.flush();
    ensure(renderer.snapshotBudget().submissions==shared.submissions,"Paused reader submitted extra work");
    renderer.pauseOutput(false,2);
    render(27,false);renderer.flush();
    shared=renderer.snapshotBudget();
    ensure(!shared.live&&!shared.reserved&&shared.drawn==initial.drawn+1&&
           shared.deliveries==initial.deliveries+2&&shared.stages==initial.stages+4&&
           shared.submissions==initial.submissions+2,
           "Replaying a shared image repeated a raster or failed to retire");
    renderer.setCaptures({});
    withdrawn.finish();ready.finish();paused.finish();
    ensure(withdrawn.stats().written==0&&ready.stats().written==1&&paused.stats().written==1&&
           withdrawn.stats().dropped==1&&ready.stats().dropped==1&&paused.stats().dropped==1,
           "Coalesced queue lost a reader's gap chain");
    std::cout<<"coalesced writers=3 snapshots=1 deliveries=2 cancelled=1 rejected=3 stages=4\n";
    std::cout<<"deferred accepted="<<q.accepted<<" cancelled="<<q.cancelled<<" rejected="<<q.rejected
             <<" peak_bytes="<<q.peakHeldBytes<<" max_lag="<<q.maxLagFrames<<'\n';
}
} // namespace
int main(int argc,char** argv)try{
    const bool release=argc==5&&std::string_view(argv[4])=="--withdraw";
    studio::ensure(argc==4||release,"Expected app bin, GPU cases and an output folder");
    studio::Device device;
    device.init({},true,UINT32_MAX,14);
    run(device,argv[1],argv[2],argv[3],release);
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Vulkan diagnostics");
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';return 1;
}
