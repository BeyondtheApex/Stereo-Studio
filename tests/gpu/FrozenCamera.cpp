// Compare delayed geometry and material draws against the exact frame's
// linear target. The queue gate makes cancellation exercise an actual fence.
#include "runtime/StudioSource.hpp"
#include "core/Digest.hpp"
#include "runtime/Session.hpp"
#include "QueueGate.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>

namespace {
using namespace studio;
constexpr VkExtent2D size{320,180};
constexpr auto bytes=size.width*size.height*8u;
constexpr uint64_t budget=512ull*1024*1024;
bool identical(Buffer& a,Buffer& b){
    ensure(a.bytes==bytes&&b.bytes==bytes,"Unexpected HDR readback extent");
    a.invalidate();b.invalidate();
    return !std::memcmp(a.mapped,b.mapped,bytes);
}

// The original controls exercise one mono camera. Here the live program,
// view order, coverage and draw resources change before the old raster.
// Raw readbacks prove both HDR and device depth without encoder rounding.
void checkRoutes(const fs::path& source,Session& session,SceneRenderer& renderer,Jobs& jobs,
                 uint32_t& frame,uint32_t& start,auto& output,auto& submit,auto& flush){
    const auto normal=StudioSource::exportDocument(Program::read(source));
    auto load=[&](const auto& doc){
        session.open(source,Program::decode(source,doc.dump()));
        renderer.load(session.cast.members,session.eval.scene,jobs);
        start=frame;
    };
    auto compare=[](Buffer& now,Buffer& later,uint64_t length){
        ensure(now.bytes==length&&later.bytes==length,"Incorrect stereo extent");
        now.invalidate();later.invalidate();
        ensure(!std::memcmp(now.mapped,later.mapped,length),"Changed camera data after rebind");
        auto* data=static_cast<const std::byte*>(now.mapped);
        ensure(std::memcmp(data,data+length/2,length/2),"Camera lanes unexpectedly identical");
    };
    for(const std::string_view kind:{"auto","disabled","strict"}){
        const bool strict=kind=="strict",split=kind=="disabled";
        auto document=normal;
        auto& graph=document["outputs"];
        auto& camera=graph["pipelines"][1];
        camera["views"]=graph["pipelines"][0]["views"];
        camera["samples"]=4;
        camera["grouping"]=std::string(kind);
        camera["outputs"].push_back({{"name","distance"},{"stage","depth"}});
        if(strict){
            camera["views"].push_back(normal.at("outputs").at("pipelines")[1].at("views")[0]);
            camera["groups"]=nlohmann::json::array({
                {{"views",{"right","left"}}},{{"views",{"center"}}}});
        }
        for(auto& t:graph["targets"])if(t["name"]=="record")t["layers"]=2;
        auto& binds=graph["bindings"];
        auto& record=binds.back();
        ensure(record["target"]=="record","Missing control output");
        record["depth"]="distance";record["targetLayer"]=0;
        record["view"]=strict?"center":"right";
        auto other=record;other["view"]="left";other["targetLayer"]=1;
        binds.push_back(other);
        load(document);
        auto generation=session.epoch;
        auto old=renderer.snapshotBudget();
        renderer.snapshotBudget(1,budget);
        FreezeCamera probe{output()};
        submit(&probe);flush();
        auto held=renderer.snapshot(probe.result);
        ensure(held&&held->depth&&held->layers==2&&held->views==(strict?3u:2u)&&
               held->batches==(split||strict?2u:1u)&&held->pipelineCount==(strict?3u:2u)&&
               held->coverageBytes>=held->views*4ull*(bytes+bytes/2)&&
               held->storageBytes>held->coverageBytes+held->copyBytes&&
               held->next==FrozenStage::Shadow&&held->heldBytes==renderer.snapshotBudget().reserved&&
               renderer.lastTiming().readbackBytes==0,"Incomplete batch, program or MSAA budget");
        const auto charge=held->heldBytes;
        ensure(renderer.cancelSnapshot(probe.result)&&!renderer.snapshotBudget().reserved,
               "Leaked preflight snapshot");
        renderer.snapshotBudget(1,charge-1);
        FreezeCamera over{output()};
        submit(&over);flush();
        ensure(!over.result&&renderer.snapshotBudget().rejected==old.rejected+1&&
               !renderer.snapshotBudget().reserved&&!renderer.snapshotBudget().live&&
               !renderer.lastTiming().frozenBytes,"Partially funded camera recorded GPU copies");
        renderer.snapshotBudget(1,charge);
        Buffer rgb,z,lateRgb,lateZ;
        FreezeCamera shot{output()};
        submit(&shot,&rgb,{},nullptr,false,&z);flush();
        ensure(shot.result&&renderer.snapshotBudget().reserved==charge&&
               renderer.lastTiming().readbackBytes==3*bytes,"Missing exact-budget stereo reference");
        auto replacement=normal;
        replacement["world"]["instances"][1]["paint"]["rgb"]={0.75,0.12,0.04};
        load(replacement);
        ensure(session.epoch!=generation&&!renderer.captureShape(false).depth,"Old live plan persisted");
        for(auto next:{FrozenStage::Scene,FrozenStage::Readback}){
            submit(nullptr,nullptr,{shot.result,nullptr,1});flush();
            auto pending=renderer.snapshot(shot.result);
            ensure(pending&&pending->next==next&&pending->phase==FrozenPhase::Ready&&
                   !renderer.lastTiming().readbackBytes&&pending->heldBytes==renderer.snapshotBudget().reserved,
                   "Failed to pause across a plan replacement");
            if(next==FrozenStage::Readback)ensure(pending->heldBytes>=3*bytes&&
                pending->heldBytes<=held->storageBytes-held->coverageBytes-held->copyBytes,
                "Did not retire transient coverage or retain required planes");
        }
        submit(nullptr,nullptr,{shot.result,&lateRgb,1,&lateZ});flush();
        auto done=renderer.snapshotBudget();
        ensure(!renderer.snapshot(shot.result)&&!done.reserved&&!done.live&&
               done.cancelled==old.cancelled+1&&done.captured==old.captured+2&&
               done.drawn==old.drawn+1&&done.stages==old.stages+3&&done.deliveries==old.deliveries+1&&
               renderer.lastTiming().readbackBytes==3*bytes,"Snapshot queue did not drain");
        compare(rgb,lateRgb,2*bytes);compare(z,lateZ,bytes);
        std::cout<<"retained_views="<<kind<<" views="<<held->views<<" batches="<<held->batches
                 <<" bytes="<<charge<<" coverage="<<held->coverageBytes<<" read="<<3*bytes<<'\n';
    }
}

// The reference for complete alpha rejection is a character whose indexed
// triangles are all degenerate. A color-only fix would leave its shadow.
void checkCutout(Options& opt,const fs::path& out,Session& session,SceneRenderer& renderer,
                 uint32_t& frame,uint32_t& start,auto& output,auto& submit,auto& flush){
    renderer.snapshotBudget(1,budget);
    auto load=[&](const char* name){
        opt.avatar=out/(std::string(name)+".gltf");
        session.open(opt.ir);
        start=frame;
    };
    Buffer visible,empty,now,late;
    auto shot=[&](const char* name,bool masked,Buffer& raw){
        load(name);
        FreezeCamera frozen{output()};
        submit(&frozen,&raw);flush();
        auto saved=renderer.snapshot(frozen.result);
        ensure(saved&&saved->phase==FrozenPhase::Ready&&saved->next==FrozenStage::Shadow&&
               saved->pipelineCount==(masked?3u:2u),"Incorrect alpha shadow program");
        return frozen.result;
    };
    auto replay=[&](FrozenTicket ticket,Buffer& raw){
        submit(nullptr,nullptr,{ticket,&late});flush();
        ensure(identical(raw,late)&&!renderer.snapshotBudget().live&&!renderer.snapshotBudget().reserved,
               "Delayed cutout did not retain the original shadow, maps and geometry");
    };
    auto control=shot("opaque",false,visible);
    const auto generation=session.epoch;
    bool rejected=false;
    try{load("mask");}
    catch(const std::invalid_argument& e){
        rejected=std::string_view(e.what()).find("Unknown scene shader shadowCutoutDepth")!=std::string_view::npos;
        if(!rejected)throw;
    }
    ensure(rejected&&session.epoch==generation,"Incomplete masked package replaced the live program");
    replay(control,visible);
    fs::rename(out/"native",out/"rejected");
    fs::rename(out/"ready",out/"native");
    replay(shot("empty",false,empty),empty);
    ensure(!identical(visible,empty),"Character is outside the control camera");
    unsigned cases=0;
    for(const char* name:{"mask","edge","blend","blendEdge","transparent","pattern"}){
        auto ticket=shot(name,true,now);
        const auto key=std::string_view(name);
        const bool full=key=="edge"||key=="blendEdge";
        const bool partial=key=="pattern";
        ensure(identical(now,visible)==full&&identical(now,empty)==(!partial&&!full),
               "Incorrect color or projected shadow for "+std::string(name));
        load("opaque");
        replay(ticket,now);
        ++cases;
    }
    std::cout<<"cutout_cases="<<cases<<" references=2 rejected=1 replays="<<cases+2<<" bytes="<<bytes<<'\n';
}

void exercise(Device& device,const fs::path& root,const fs::path& cases,const fs::path& out,bool mixed,bool routes,bool cutout){
    Options opt;
    opt.headless=opt.validate=opt.noCapture=opt.profile=true;
    opt.interpolatePhysics=true;
    opt.pad=opt.fluid=mixed;
    opt.rate=120;opt.fps=90;
    opt.app=root;opt.ir=cases/"camera-only.ir.json";opt.spv=root/"spv";opt.extent=size;opt.shadow=256;
    Jobs jobs(4);
    Buffer reference,changed,late,same,local;
    Capture oracle({.directory=out/"oracle",.mode=CaptureMode::Exact});
    Capture camera({.directory=out/"delayed",.queueDepth=1});
    SceneRenderer renderer(device,size,opt.shadow,cutout?out/"native":opt.spv);
    renderer.setCapture(&camera);
    Session session(device,renderer,opt,jobs);
    auto output=[&]{
        auto& targets=session.eval.graph.outputs->targets;
        auto it=std::ranges::find(targets,"record",&wire::OutputTarget::name);
        ensure(it!=targets.end(),"Camera output not bound");
        return uint32_t(it-targets.begin());
    };
    uint32_t frame=0,start=0;
    const auto epoch=session.epoch;
    uint32_t maxPinned=0;
    auto submit=[&](FreezeCamera* freeze=nullptr,Buffer* immediate=nullptr,FrozenRead replay={},
                    gpu::test::QueueGate* gate=nullptr,bool reject=false,Buffer* zRead=nullptr){
        const auto slot=frame%Frames;
        ensure(renderer.begin(slot),"Expected a free presentation slot");
        const auto t=double(frame-start)/opt.fps;
        Measure m;
        m.frame=m.presentation=frame;m.displaySeconds=m.sampleSeconds=t;
        Inputs input;input.desktop.timestamp=t;
        auto state=session.frame(StepWindow::sample(t,opt.rate),input,m,16.f/9.f,nullptr);
        ensure(state.simulation&&state.physics.tick==timeTick(t,opt.rate),"Wrong simulation tick");
        if(mixed){
            const auto& dyn=state.physics.dynamics;
            ensure(dyn.pad.buffer&&dyn.padColumns>1&&dyn.padRows>1&&dyn.fluid.buffer&&dyn.fluidCount,
                   "Frozen mixed test requires simulated pad and fluid channels");
        }
        const auto world=state.simulation->world,seq=state.simulation->sequence;
        const auto prev=state.previous?state.previous->sequence:0;
        const auto generation=state.simulation->state.generation;
        ReadRequest request;
        request.version=state.version;request.id=frame;request.seconds=t;
        request.options=session.eval.scene.output;
        request.options.exposureEV=float(frame%3)-1.f;
        request.timing.physicsTick=m.tick;request.timing.sampleSeconds=t;request.timing.displaySeconds=t;
        auto prepared=renderer.prepare(slot,session.cast.members,state);
        state.simulation.reset();state.previous.reset();
        if(reject){
            auto invalid=request;invalid.replay=replay;
            bool refused=false;
            try{renderer.draw(std::move(prepared),{},invalid);}
            catch(const std::exception&){refused=true;}
            ensure(refused,"Read a cancelled or unready camera");
            replay={};
        }
        OutputRead read{output(),immediate,zRead};
        if(immediate)request.outputs={&read,1};
        if(freeze)request.freeze={freeze,1};
        request.replay=replay;
        if(gate)gate->hold();
        renderer.draw(std::move(prepared),{},request);
        if(gate)gate->afterSubmit();
        if(freeze&&freeze->result){
            const auto info=renderer.snapshot(freeze->result);
            ensure(info&&info->phase==FrozenPhase::Copying&&info->frame==frame&&info->id==frame&&info->version==m.version&&
                   info->seconds==t&&info->world==world&&info->sequence==seq&&info->lowerSequence==prev&&
                   info->tick==session.shown.tick&&info->physicsGeneration==generation&&info->program&&info->stage&&
                   info->materials&&info->pipelineCount&&info->assetBytes&&info->storageBytes>info->copyBytes&&
                   info->extent.width==size.width&&info->extent.height==size.height,"Stale snapshot metadata");
        }
        auto pins=uint32_t(session.stream->stats().pinned);
        ensure(pins<=2*Frames,"Delayed camera retained extra physical publications");
        maxPinned=std::max(maxPinned,pins);
        ++frame;
    };
    auto flush=[&]{
        renderer.flush();
        ensure(!session.stream->stats().pinned,"Snapshot retained solver slots after retirement");
    };
    if(cutout){
        checkCutout(opt,out,session,renderer,frame,start,output,submit,flush);
        return;
    }
    if(routes){
        checkRoutes(opt.ir,session,renderer,jobs,frame,start,output,submit,flush);
        return;
    }
    renderer.snapshotBudget(1,1);
    FreezeCamera rejected{output()};
    submit(&rejected);flush();
    ensure(!rejected.result&&renderer.snapshotBudget().rejected==1&&!renderer.snapshotBudget().live&&
           !renderer.snapshotBudget().reserved,"Camera exceeded byte budget");
    renderer.snapshotBudget(2,budget);
    FreezeCamera first{output()};
    submit(&first,&reference);
    auto held=renderer.snapshot(first.result);
    ensure(held&&held->lowerSequence&&held->sequence!=held->lowerSequence,
           "Expected a presentation interpolated from two independent publications");
    ensure(held->pipelineCount==(mixed?3u:2u),"Unexpected world grid pipeline");
    const auto total=held->assetBytes+held->storageBytes;
    ensure(total==renderer.snapshotBudget().reserved,"Incomplete camera accounting");
    submit(nullptr,nullptr,{first.result,&late},nullptr,true);
    flush();
    ensure(renderer.snapshot(first.result)->phase==FrozenPhase::Ready,"Exposure not delivered");
    FreezeCamera second{output()};
    submit(&second);
    flush();
    ensure(second.result&&renderer.snapshotBudget().live==2&&renderer.lastTiming().views==2&&
           renderer.lastTiming().readbackBytes==0,"Freeze forced immediate camera drawing");
    const auto partner=renderer.snapshot(second.result);
    ensure(partner&&partner->stage==held->stage&&partner->materials==held->materials&&
           renderer.snapshotBudget().reserved==total+partner->storageBytes,
           "Immutable stage or material allocation charged once per camera");
    FreezeCamera full{output()};
    submit(&full);
    ensure(!full.result&&renderer.snapshotBudget().rejected==2,"Ignored snapshot count");
    submit(nullptr,nullptr,{second.result,&same});
    flush();
    ensure(!renderer.snapshot(second.result)&&renderer.snapshotBudget().live==1,"Replay lease was not released");
    ensure(renderer.snapshotBudget().reserved==total,"Shared charge vanished before its last user");
    same.invalidate();ensure(same.bytes==bytes,"Missing same-generation replay");

    // Two old-world exposures coexist. Keep one for the writer and one
    // for a direct, full binary16 comparison after program replacement.
    Buffer early,other;
    FreezeCamera writerA{output()};
    submit(&writerA,&early);flush();
    auto sendOracle=[&](FrozenTicket token,Buffer& data){
        auto info=renderer.snapshot(token);
        ensure(info&&info->phase==FrozenPhase::Ready&&data.bytes==bytes,"Reference unavailable");
        data.invalidate();
        CaptureFrame shot;
        shot.id=info->id;shot.version=info->version;shot.timeSeconds=info->seconds;
        shot.width=size.width;shot.height=size.height;shot.layers=1;shot.eye=CaptureEye::Mono;
        shot.outputs=info->output;shot.timing=info->timing;
        shot.rgba={static_cast<const uint16_t*>(data.mapped),bytes/2};
        ensure(oracle.submit(shot)==CaptureResult::Accepted,"Immediate image rejected");
    };
    sendOracle(writerA.result,early);
    auto part=[&](FrozenTicket token,uint32_t limit,FrozenStage expected){
        auto before=renderer.snapshotBudget();
        submit(nullptr,nullptr,{token,nullptr,limit});
        flush();
        auto info=renderer.snapshot(token);
        auto stats=renderer.snapshotBudget();
        ensure(info&&info->phase==FrozenPhase::Ready&&info->next==expected&&
               !renderer.lastTiming().readbackBytes&&stats.stages==before.stages+limit,
               "Incomplete camera stage crossed the requested boundary");
        if(expected==FrozenStage::Readback){
            ensure(info->heldBytes>=bytes&&info->heldBytes<2*bytes&&stats.reserved<before.reserved,
                   "A rasterized camera retained scene resources");
        }
    };
    part(writerA.result,0,FrozenStage::Shadow);
    part(writerA.result,1,FrozenStage::Scene);
    while(frame<22)submit();
    flush();
    const auto replacement=cases/"encoder.ir.json";
    auto next=StudioSource::exportDocument(Program::read(replacement));
    auto tone=Program::read(cases/"algorithm-tone.ir.json");
    next["outputs"]["pipelines"][1]["nodes"]=StudioSource::exportDocument(tone).at("nodes");
    next["world"]["instances"][1]["paint"]["rgb"]={0.72,0.1,0.06};
    next["outputs"]["pipelines"][1]["views"][0]["camera"]["yaw"]=-0.62;
    session.open(replacement,Program::decode(replacement,next.dump()));
    // Replace source indices and material descriptors as well as the stage.
    renderer.load(session.cast.members,session.eval.scene,jobs);
    start=frame;
    ensure(session.epoch!=epoch,"Program activation reused the old epoch");
    FreezeCamera current{output()};
    submit(nullptr,nullptr,{first.result,&late});
    ensure(renderer.snapshot(first.result)->phase==FrozenPhase::Rendering,"Missing submitted replay");
    flush();
    submit(&current,&changed);
    auto fresh=renderer.snapshot(current.result);
    ensure(fresh&&held->world!=fresh->world&&held->program!=fresh->program&&held->materials!=fresh->materials&&
           held->stage!=fresh->stage,"Replacement did not allocate distinct authorities");
    const auto pinned=renderer.snapshotBudget().reserved;
    auto retained=renderer.snapshot(writerA.result);
    ensure(retained&&pinned>fresh->heldBytes&&pinned>retained->heldBytes&&
           pinned<=fresh->heldBytes+retained->heldBytes,"Replaced assets have inconsistent ownership");
    ensure(fresh->pipelineCount+1==held->pipelineCount,
           "Missing replay or secondary algorithm inherited the wrong shadow pass");
    flush();
    ensure(identical(reference,late)&&!identical(reference,changed),"Deferred raster mixed incompatible frames");
    ensure(!renderer.snapshot(first.result),"Retired camera remained readable");
    submit(nullptr,nullptr,{current.result,&local});
    flush();
    ensure(identical(local,changed),"Local shadowless algorithm ignored during replay");
    submit(nullptr,nullptr,{first.result,&late},nullptr,true);
    flush();

    // A full realtime destination keeps the frame ready. The first delayed
    // replay occupies the one-slot queue while foreground presentation goes on.
    FreezeCamera writerB{output()};
    submit(&writerB,&other);flush();
    sendOracle(writerB.result,other);
    oracle.finish();
    // A retired shadow from the old renderer feeds a new frame's graph.
    // The second camera has no shadow stage and consumes only one pass here.
    part(writerA.result,1,FrozenStage::Readback);
    part(writerB.result,1,FrozenStage::Readback);
    ensure(renderer.snapshotBudget().reserved<4*bytes,"Writer pressure retained obsolete materials");
    renderer.pauseOutput(true);
    submit(nullptr,nullptr,{writerA.result});
    for(unsigned i=0;i<Frames+1;++i)submit(nullptr,nullptr,{writerB.result});
    auto pending=renderer.outputStats();
    ensure(pending.delayedRetries==Frames+1&&pending.pending==1&&pending.heldBytes==bytes&&
           !renderer.snapshot(writerA.result)&&renderer.snapshot(writerB.result)->phase==FrozenPhase::Ready,
           "An occupied writer lost an exposure or retained its whole GPU generation");
    renderer.pauseOutput(false);
    for(unsigned i=0;i<240;++i){
        submit(nullptr,nullptr,{writerB.result});
        if(renderer.snapshot(writerB.result)->phase==FrozenPhase::Rendering)break;
    }
    flush();
    ensure(!renderer.snapshot(writerB.result)&&renderer.outputStats().accepted==2,
           "Unblocked camera did not deliver postponed rasterization");
    FreezeCamera unused{output()};
    submit(&unused);flush();
    part(unused.result,1,FrozenStage::Readback);
    ensure(renderer.cancelSnapshot(unused.result)&&!renderer.cancelSnapshot(unused.result)&&
           !renderer.snapshotBudget().live,"Ready cancellation failed");

    FreezeCamera interrupted{output()};
    gpu::test::QueueGate copying(device);
    submit(&interrupted,nullptr,{},&copying);
    ensure(interrupted.result&&renderer.cancelSnapshot(interrupted.result)&&
           renderer.snapshot(interrupted.result)->phase==FrozenPhase::Cancelling&&renderer.snapshotBudget().reserved,
           "Released a transfer in flight");
    copying.release();flush();
    ensure(!renderer.snapshot(interrupted.result)&&!renderer.snapshotBudget().reserved,"Leaked cancelled capture");
    FreezeCamera final{output()};
    submit(&final);flush();
    gpu::test::QueueGate writing(device);
    submit(nullptr,nullptr,{final.result},&writing);
    ensure(renderer.cancelSnapshot(final.result)&&renderer.snapshotBudget().reserved,"Freed delayed draw while recording");
    writing.release();flush();
    renderer.setCapture(nullptr);
    camera.finish();
    ensure(camera.stats().written==2&&oracle.stats().written==2&&!camera.stats().dropped&&
           renderer.outputStats().cancelled==1,"A cancelled or duplicate camera reached the writer");
    auto stats=renderer.snapshotBudget();
    ensure(!stats.live&&!stats.reserved&&stats.rejected==2&&stats.cancelled==3&&stats.maxLag>=20&&
           stats.captured==8&&stats.drawn==6&&stats.stages==16&&stats.submissions==10&&stats.paused==1&&
           stats.peak<=stats.limit,"Invalid snapshot accounting");
    // Manual readbacks carry raw D32 for the caller. Keep a paired image
    // through the raster boundary and restore a color-only plan before the
    // final transfer. Both buffers are independently protected by the fence.
    const auto rawCase=cases/"camera-only.ir.json";
    auto paired=StudioSource::exportDocument(Program::read(rawCase));
    auto& graph=paired["outputs"];
    graph["pipelines"][1]["outputs"].push_back({{"name","distance"},{"stage","depth"}});
    for(auto& binding:graph["bindings"])if(binding["target"]=="record")binding["depth"]="distance";
    session.open(rawCase,Program::decode(rawCase,paired.dump()));
    renderer.load(session.cast.members,session.eval.scene,jobs);
    start=frame;
    ensure(renderer.captureShape(false).depth&&renderer.captureShape(true).depth,"Missing bound camera depth");
    Buffer rgbNow,zNow,rgbLater,zLater;
    FreezeCamera shutter{output()};
    submit(&shutter,&rgbNow,{},nullptr,false,&zNow);flush();
    const auto before=renderer.snapshot(shutter.result);
    ensure(before&&before->depth&&before->clip.nearPlane>0&&before->clip.farPlane>before->clip.nearPlane&&
           before->next==FrozenStage::Shadow,"Missing frozen depth projection");
    submit(nullptr,nullptr,{shutter.result,&rgbLater,UINT32_MAX,&rgbLater},nullptr,true);
    flush();
    submit(nullptr,nullptr,{shutter.result,nullptr,2});flush();
    const auto stored=renderer.snapshot(shutter.result);
    ensure(stored&&stored->next==FrozenStage::Readback&&stored->heldBytes>=bytes+bytes/2&&
           stored->heldBytes==renderer.snapshotBudget().reserved,"Z was released prematurely");
    session.open(rawCase,Program::read(rawCase));
    renderer.load(session.cast.members,session.eval.scene,jobs);
    start=frame;
    ensure(!renderer.captureShape(false).depth,"Old attachment leaked into a new plan");
    submit(nullptr,nullptr,{shutter.result,&rgbLater,1,&zLater});flush();
    ensure(identical(rgbNow,rgbLater)&&zNow.bytes==bytes/2&&zLater.bytes==zNow.bytes&&
           !renderer.snapshotBudget().reserved,"Manual raw camera readback lost an attachment");
    zNow.invalidate();zLater.invalidate();
    ensure(!std::memcmp(zNow.mapped,zLater.mapped,zNow.bytes),"Raw D32 changed across frozen replay");
    std::cout<<"manual_depth="<<zLater.bytes<<"\n";
    std::cout<<"delayed frames="<<frame<<" captures="<<stats.captured<<" replays="<<stats.drawn
             <<" copy_bytes="<<held->copyBytes<<" asset_bytes="<<held->assetBytes<<" storage_bytes="<<held->storageBytes
             <<" peak="<<stats.peak<<" max_lag="<<stats.maxLag<<" pinned="<<maxPinned
             <<" stages="<<stats.stages<<" submissions="<<stats.submissions<<" paused="<<stats.paused<<'\n';
}
// Collect raw data only. Quantiles, paired controls and image equality are
// handled by compare_frozen.py after all native processes exit.
void measure(Device& device,const fs::path& root,const fs::path& cases,
             const fs::path& out,std::string_view mode,bool full){
    const auto extent=full?VkExtent2D{1920,1080}:size;
    const auto readBytes=extent.width*extent.height*8u;
    const bool later=mode!="immediate",chunked=mode=="chunked";
    constexpr uint32_t total=132,lag=10;
    // Leave an identical, unambiguous boundary at frame 24 on both methods.
    auto shutter=[](uint32_t f){return f%6==0&&f!=18&&f+lag<total;};
    struct FrameReport {
        RenderTiming gpu{};
        double wait{},work{},prepare{},submit{},elapsed{},interval{},physics{},animation{};
        uint64_t tick{},version{},lower{},upper{},reserved{},pinned{};
        uint32_t pending{};
    };
    std::array<FrameReport,total> rows{};
    std::array<FreezeCamera,total> exposures{};
    std::array<Buffer,total> raw;
    Buffer pair;
    Options opt;
    opt.headless=opt.noCapture=true;opt.validate=false;opt.interpolatePhysics=true;opt.profile=true;
    opt.rate=120;opt.fps=90;
    opt.app=root;opt.ir=cases/"camera-only.ir.json";opt.spv=root/"spv";opt.extent=extent;opt.shadow=full?1024:256;
    Jobs jobs(4);
    SceneRenderer renderer(device,extent,opt.shadow);
    Session session(device,renderer,opt,jobs);
    auto target=[&](std::string_view name){
        auto& targets=session.eval.graph.outputs->targets;
        auto it=std::ranges::find(targets,name,&wire::OutputTarget::name);
        ensure(it!=targets.end(),"Missing target");
        return uint32_t(it-targets.begin());
    };
    const uint32_t record=target("record"),display=target("pair");
    const auto shape=renderer.captureShape(false);
    ensure(renderer.captureStreams().size()==1&&renderer.captureName(0)=="record"&&
           shape.width==extent.width&&shape.height==extent.height&&(shape.layers==1||shape.layers==2)&&
           !shape.depth,"Expected one full-size linear camera");
    const auto shotBytes=readBytes*shape.layers;
    for(uint32_t i=0;i<total;++i)if(shutter(i))raw[i]=device.buffer(shotBytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT,true,true);
    pair=device.buffer(readBytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT,true,true);
    // Keep the historical mono limit. Stereo coverage and individual
    // resolve images for several views have a separate admission budget.
    renderer.snapshotBudget(3,shape.layers==1?budget:3*budget);
    renderer.setTimingSink([&](const RenderTiming& t){
        ensure(t.frame<total&&t.total>=0&&rows[t.frame].gpu.total<0,"Missing or duplicate GPU retirements");
        rows[t.frame].gpu=t;
    });
    auto ms=[](auto a,auto b){return std::chrono::duration<double,std::milli>(b-a).count();};
    auto start=Clock::now(),previous=start;
    for(uint32_t i=0;i<total;++i){
        auto& r=rows[i];
        const auto slot=i%Frames;
        auto began=Clock::now();
        ensure(renderer.begin(slot),"No available slot");
        auto ready=Clock::now();
        const auto t=double(i)/opt.fps;
        Measure m;m.frame=m.presentation=i;m.displaySeconds=m.sampleSeconds=t;
        Inputs inputs;inputs.desktop.timestamp=t;
        auto state=session.frame(StepWindow::sample(t,opt.rate),inputs,m,16.f/9.f,nullptr);
        ensure(state.simulation&&state.physics.tick==timeTick(t,opt.rate),"Display and physics diverged");
        r.tick=session.shown.tick;r.version=state.version;r.upper=state.simulation->sequence;
        if(state.previous)r.lower=state.previous->sequence;
        auto computed=Clock::now();
        auto prepared=renderer.prepare(slot,session.cast.members,state);
        state.simulation.reset();state.previous.reset();
        ReadRequest request;request.id=i;request.version=m.version;request.seconds=t;
        OutputRead read;
        if(shutter(i)){
            if(later){exposures[i].target=record;request.freeze={&exposures[i],1};}
            else {read={record,&raw[i]};request.outputs={&read,1};}
        }
        // Distinct residues modulo six. Each subpass has time to retire
        // before the next one, while the same 90/120 Hz workload advances.
        if(later)for(uint32_t age:{3u,7u,lag}){
            if(i<age||(!chunked&&age!=lag)||!shutter(i-age))continue;
            const auto& sample=exposures[i-age];
            auto info=renderer.snapshot(sample.result);
            ensure(info&&info->phase==FrozenPhase::Ready&&info->id==i-age&&info->version==rows[i-age].version,
                   "Unavailable delayed image");
            request.replay={sample.result,age==lag?&raw[i-age]:nullptr,chunked?1u:3u};
        }
        if(i+1==total){read={display,&pair};request.outputs={&read,1};}
        auto queued=Clock::now();
        renderer.draw(std::move(prepared),{},request);
        auto ended=Clock::now();
        auto stats=renderer.snapshotBudget();
        ensure(!stats.rejected&&stats.live<=3,"Capture pressure changed the workload");
        r.pending=stats.live;r.reserved=stats.reserved;r.pinned=session.stream->stats().pinned;
        r.wait=ms(began,ready);r.work=ms(ready,computed);r.prepare=ms(computed,queued);
        r.submit=ms(queued,ended);r.elapsed=ms(began,ended);r.interval=ms(previous,ended);
        r.physics=m.physics;r.animation=m.motion;previous=ended;
    }
    renderer.flush();
    auto wall=ms(start,Clock::now());
    auto stats=renderer.snapshotBudget();
    ensure(!stats.live&&!stats.reserved&&stats.maxLag==(later?lag:0)&&
           stats.captured==(later?20:0)&&stats.drawn==stats.captured&&stats.stages==stats.captured*3&&
           stats.submissions==stats.captured*(chunked?3:1)&&!session.stream->stats().pinned,
           "Undelivered or duplicated snapshots");
    std::ofstream stream(out/"metrics.csv");
    stream<<"frame,tick,version,lower,upper,wait,work,prepare,submit,elapsed,interval,physics,animation,"
             "gpu,skin,shadow,scene,copy,output,freeze,replay,copy_bytes,upload_bytes,read_bytes,"
             "draws,views,pending,pinned,reserved\n";
    auto dump=[&](Buffer& buffer,const std::string& name){
        buffer.invalidate();
        const auto expected=name=="eyes.rgba8"?readBytes:shotBytes;
        ensure(buffer.bytes==expected,"Unexpected payload size");
        if(name=="eyes.rgba8"||shape.layers==2){
            auto* p=static_cast<const std::byte*>(buffer.mapped);
            ensure(std::memcmp(p,p+expected/2,expected/2),"Expected distinct stereo layers");
        }
        if(full){
            // Measurements are complete. Preserve the per-frame byte identity
            // without writing a full duplicate set of HD images for every run.
            auto data=std::span(static_cast<const std::byte*>(buffer.mapped),size_t(expected));
            std::cout<<"payload "<<name<<' '<<expected<<' '<<assets::hexDigest(data)<<'\n';
            return;
        }
        std::ofstream file(out/name,std::ios::binary);
        file.write(static_cast<const char*>(buffer.mapped),expected);
        file.close();ensure(bool(file),"Cannot save comparison payload");
    };
    for(unsigned i=0;i<total;++i){
        auto& r=rows[i];auto& t=r.gpu;
        ensure(t.frame==i&&t.total>=0&&t.frozenCopy>=0&&t.frozenRaster>=0,"Missing device timings");
        stream<<i<<','<<r.tick<<','<<r.version<<','<<r.lower<<','<<r.upper<<','
              <<r.wait<<','<<r.work<<','<<r.prepare<<','<<r.submit<<','<<r.elapsed<<','<<r.interval<<','
              <<r.physics<<','<<r.animation<<','<<t.total<<','<<t.skin<<','<<t.shadow<<','<<t.scene<<','
              <<t.copy<<','<<t.display<<','<<t.frozenCopy<<','<<t.frozenRaster<<','<<t.frozenBytes<<','
              <<t.uploadBytes<<','<<t.readbackBytes<<','<<t.draws<<','<<t.views<<','<<r.pending<<','
              <<r.pinned<<','<<r.reserved<<'\n';
        if(shutter(i))dump(raw[i],std::to_string(i)+".rgba16f");
    }
    stream.close();ensure(bool(stream),"Cannot save metrics");
    dump(pair,"eyes.rgba8");
    std::cout<<"compare deferred="<<int(later)+int(chunked)<<" frames="<<total<<" lag="<<stats.maxLag
             <<" peak="<<stats.peak<<" wall_ms="<<wall<<'\n';
}
}
int main(int argc,char** argv)try{
    using namespace studio;
    const bool full=argc==6&&std::string_view(argv[5])=="--hd";
    const auto mode=argc==5||full?std::string_view(argv[4]):std::string_view{};
    const bool benchmark=mode=="immediate"||mode=="delayed"||mode=="chunked";
    const bool mixed=mode=="--mixed";
    const bool routes=mode=="--routes",cutout=mode=="--cutout";
    ensure(argc==4||benchmark||((routes||mixed||cutout)&&!full),"Expected app bin, output case folder and destination");
    Device device;
    device.init({},!benchmark,UINT32_MAX,14);
    if(benchmark)measure(device,argv[1],argv[2],argv[3],mode,full);
    else exercise(device,argv[1],argv[2],argv[3],mixed,routes,cutout);
    device.destroy();
    ensure(!device.validationErrors&&!device.validationWarnings,"Vulkan synchronization or API diagnostics");
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
