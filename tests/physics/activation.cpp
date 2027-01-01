// A real application activation failure after CPU import, shader checks,
// and candidate solver creation, before device publication. No test hook.
#include "runtime/StudioSource.hpp"
#include "runtime/Session.hpp"
#include "Handoff.hpp"
#include "gpu/graph/Transfers.hpp"
#include "bridge/PhysicsBindings.hpp"
#include "../gpu/TestFrame.hpp"
#include "../gpu/TimelineGates.hpp"
#include <condition_variable>
#include <future>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string_view>
#if defined(_WIN32)
#include <windows.h>
#undef DrawState
#endif

namespace {
using namespace studio;

using gpu::test::DelayedQueue;
using gpu::test::Signal;

std::vector<std::byte> snapshotBytes(Device& vk,const PhysicsRead& sample,bool mixed=false) {
    const auto& p=sample->buffers[PhysicsSample::Pose];
    ensure(p.buffer&&p.bytes,"No pose payload");
    gpu::test::Frame frame(vk);
    gpu::Resources pool(vk,1);
    auto& graph=frame.graph;
    pool.begin(graph,0);
    PhysicsRead none;
    bridge::PhysicsImports imports(graph,sample),missing(graph,none);
    const bridge::PhysicsBindings bindings{imports,{},missing,sample->sequence};
    const auto external=bindings.get(bridge::PhysicsSource::Presented,PhysicsSample::Pose);
    ensure(external && external->world==sample->world && external->generation==sample->state.generation &&
           external->sequence==sample->sequence && external->tick==sample->state.tick &&
           external->bufferBytes==p.bytes,"Changed source across world activation");
    const auto from=external->id;
    const auto second=imports.channel("Published pose",PhysicsSample::Pose,{p.buffer,p.offset,p.bytes});
    ensure(from.index==second.index && from.epoch==second.epoch && graph.resources().size()==1,
           "Duplicate external import");
    const auto& owner=graph.resources().front().producer;
    ensure(owner.version==sample->sequence&&owner.origin==sample->world,"Wrong external identity");
    bool badRange=false;
    try{imports.channel("Invalid range",PhysicsSample::Pose,{p.buffer,p.offset,p.bytes-4});}
    catch(const std::invalid_argument&){badRange=true;}
    ensure(badRange,"Changed external range accepted");
    PhysicsRead released=sample;
    bridge::PhysicsImports invalid(graph,released);
    released.reset();
    bool stale=false;
    try{invalid.channel("Dropped sample",PhysicsSample::Pose);}
    catch(const std::logic_error&){stale=true;}
    ensure(stale,"Released sample accepted");
    // Queue submission must include the graph. The immediate helper cannot
    // communicate the selected producer's timeline and destination stages.
    std::vector<gpu::ReadTicket> tickets{pool.readback(from)};
    for(auto ch:{PhysicsSample::Pad,PhysicsSample::Fluid}){
        const auto input=bindings.get(bridge::PhysicsSource::Presented,ch);
        ensure(bool(input)==mixed,"Missing snapshot during cross-queue handoff");
        if(!input)continue;
        ensure(input->sequence==sample->sequence&&input->world==sample->world&&
               input->generation==sample->state.generation&&input->tick==sample->state.tick,
               "Mixed snapshot version, world or epoch");
        tickets.push_back(pool.readback(input->id));
    }
    frame.submit(pool);
    frame.finish(pool,0);
    std::vector<std::byte> result;
    for(auto key:tickets){
        const auto data=pool.read(key);
        result.insert(result.end(),data.begin(),data.end());
    }
    graph.reset();
    bool oldId=false;
    try{imports.channel("Stale resource",PhysicsSample::Pose);}
    catch(const std::exception& e){oldId=std::string_view(e.what()).find("stale")!=std::string_view::npos;}
    ensure(oldId,"Import held a stale graph id");
    gpu::Graph foreign({vk.dev,vk.queue,vk.family+1});
    bridge::PhysicsImports misplaced(foreign,sample);
    bool wrongQueue=false;
    try{misplaced.channel("Foreign family",PhysicsSample::Pose);}
    catch(const std::exception& e){wrongQueue=std::string_view(e.what()).find("queue")!=std::string_view::npos;}
    ensure(wrongQueue,"Another queue family bypassed publication ordering");

    return result;
}

void failedLease(SimulationStream& stream,int workers,bool profile){
    Jobs jobs(workers);
    test::Handoff pipeline(workers==0);
    FrameCost nowCost,nextCost;
    auto now=pipeline.begin(0,profile?&nowCost:nullptr);
    ensure(!stream.stats().pinned,"A previous operation retained a sample");
    for(bool producer:{false,true}){
        bool caught=false;
        auto publish=[&](Measure& next,PhysicsRead& token){
            ensure(!token,"A retry inherited a failed publication");
            token=stream.latest();
            ensure(bool(token),"Stream has no initial publication");
            next.tick=token->state.tick;
            if(producer)throw std::runtime_error("simulation after acquisition");
        };
        auto record=[&]{
            if(!producer)throw std::runtime_error("recording after preparation");
        };
        try{pipeline.run(jobs,now,1,.2,publish,record);}
        catch(const std::runtime_error& error){
            const std::string_view message=error.what();
            caught=message==(producer?"simulation after acquisition":"recording after preparation");
        }
        ensure(caught&&!pipeline.ready(),"Incomplete simulation became consumable");
        ensure(!stream.stats().pinned,"Failed handoff retained a physics publication");
        // A legitimate empty submission must not return the failed sample.
        pipeline.run(jobs,now,1,.2,[](Measure&,PhysicsRead& token){
            ensure(!token,"Leaked publication reached an empty producer");
        },[]{});
        auto receipt=pipeline.begin(1,profile?&nextCost:nullptr);
        PhysicsRead read;
        ensure(pipeline.consume(receipt,1,.2,read)&&!read,"Stale publication on recovery");
        pipeline.run(jobs,now,1,.2,[&](Measure& next,PhysicsRead& token){
            token=stream.latest();
            next.tick=token->state.tick;
        },[]{});
        receipt=pipeline.begin(1,profile?&nextCost:nullptr);
        ensure(stream.stats().pinned==1&&pipeline.consume(receipt,1,.2,read)&&read&&
               stream.stats().pinned==1&&read->sequence==stream.latest()->sequence,
               "Recovered handoff lost or replaced its active lease");
        read.reset();
        ensure(!stream.stats().pinned,"A delivered handoff retained its own copy");
    }
}


// The same fixed-step writer used by a live session is stopped immediately
// before two solves. The render loop must return GPU-complete stereo frames
// during the first stop, then cancel the second through a real epoch reset.
struct StepGate {
    std::mutex mutex;
    std::condition_variable_any changed;
    uint64_t blocked{},released{};
    void observe(const RealtimeSimulation::Step& step){
        using namespace std::chrono_literals;
        if(step.tick!=4&&step.tick!=12)return;
        std::unique_lock guard(mutex);
        blocked=step.tick;
        changed.notify_all();
        const bool open=changed.wait_for(guard,step.stop,15s,[&]{return released>=step.tick;});
        ensure(open||step.stop.stop_requested(),"Render loop blocked behind the writer");
    }
    void wait(uint64_t tick){
        using namespace std::chrono_literals;
        std::unique_lock guard(mutex);
        ensure(changed.wait_for(guard,8s,[&]{return blocked==tick;}),"Solver did not reach test gate");
    }
    void release(uint64_t tick){
        std::lock_guard guard(mutex);
        released=tick;
        changed.notify_all();
    }
};

// The raw producer has solved step 3 but its additional signal is never
// released. Closing this cycle must select step 2, replay authored edges
// without its contact side effects and leave no stale consumer in epoch 2.
void retireCycle(Device& vk,const fs::path& root){
    using namespace std::chrono_literals;
    using Json=nlohmann::json;
    Options o;
    o.simulation=wire::SimulationMode::Realtime;
    o.headless=o.validate=o.loop=o.paused=true;
    o.rate=120;o.app=root;o.spv=root/"spv";o.extent={320,180};
    o.ir=root/"authoring/studio.ir.json";
    auto ir=StudioSource::readDocument(o.ir);
    ir["sequence"]={{"version",1},{"markers",Json::array({
        {{"at",.01},{"name","published"}},{{"at",.023},{"name","pending"}},
        {{"at",ir.at("duration")},{"name","last"}}})}};
    auto& rules=ir["behaviors"];
    rules["version"]=1;
    rules["rules"].push_back({{"when",{{"event","marker"},{"marker","pending"}}},{"actions",Json::array({
        {{"op","capture"}},{{"op","scalar"},{"target",{{"property",uint32_t(contract::PropertyId::CameraYaw)}}},
                            {"value",.71}}})}});
    Signal signal(vk);
    SceneRenderer renderer(vk,o.extent,512);
    Jobs jobs(2);
    Session s(vk,renderer,o,jobs,{},StudioSource::compile(o.ir,std::move(ir)));
    s.realtime->start([&](const auto& step){
        return step.tick==3?gpu::TimelinePoint{signal.timeline,1}:gpu::TimelinePoint{};
    });
    Inputs input;
    const auto start=StepWindow::solved(4,o.rate);
    input.desktop.timestamp=start.at;
    Measure initial;
    s.frame(start,input,initial,16.f/9.f,nullptr);
    s.shown.events.count=0;
    const auto until=Clock::now()+8s;
    while(s.stream->latest()->state.tick<3){
        ensure(Clock::now()<until,"Real producer never reached its signal");
        std::this_thread::yield();
    }
    ensure(renderer.begin(0),"Cannot begin terminal draw");
    Measure m;
    const auto before=Clock::now();
    auto chosen=s.finishCycle(input,m);
    const auto elapsed=millis(before);
    const gpu::TimelinePoint withheld{signal.timeline,1};
    ensure(withheld.query(vk.dev)==VK_NOT_READY&&s.fixedWorld->completedTick()==3&&
           chosen.raw->state.tick==2&&s.shown.tick==2&&s.shown.feedback.capture&&
           !s.realtime->active()&&s.shown.totals.steps==2,"Leaked speculative solve");
    uint32_t count{};
    auto& signals=s.shown.events;
    for(size_t i=0;i<signals.count;++i){
        auto& e=signals.items[i];
        if(e.type!=EventType::Marker)continue;
        ensure(e.value==count&&e.serial==count+2,"Lost or repeated authored edge");
        if(e.value==1)ensure(e.applied==2&&!e.firstInputTick,"Speculative receipt leaked into closure");
        ++count;
    }
    ensure(count==3&&elapsed<2000,"Missed marker or stalled on an unready signal");
    auto draw=s.frame(chosen.time,input,m,16.f/9.f,nullptr,&chosen);
    ensure(std::abs(s.eval.scene.camera.yaw-.71f)<1.e-6&&m.tick==2&&
           s.shown.matches(s.activeWorld,s.epoch,draw.simulation),"Terminal pose used wrong commands or lease");
    // Submit to the actual renderer before the unresolved signal has fired.
    ReadRequest request;
    request.version=draw.version;
    s.submit(m,{},input,{0,draw,{},request});
    renderer.flush();
    s.reset();
    bool stale=false;
    try{s.frame(chosen.time,input,m,16.f/9.f,nullptr,&chosen);}
    catch(const std::exception& error){stale=std::string_view(error.what()).find("Stale prepared snapshot")!=std::string_view::npos;}
    ensure(stale&&s.epoch==2&&s.shown.tick==0&&!s.shown.events.count&&!s.shown.feedback.capture&&
           chosen.raw->state.tick==2&&withheld.query(vk.dev)==VK_NOT_READY,"Crossed retired epoch");
    std::cout<<"retire raw=3 shown=2 markers="<<count<<" cancelled=1 stop_ms="<<elapsed<<'\n';
}

// CPU stalls exercise a delayed writer. Queue stalls hold a real SDK
// submission after the preceding sample became safe for consumers.
void realtimePlayback(Device& vk,const fs::path& root,bool cpu,bool queueStall,bool mixed,bool longFocus){
    Options options;
    options.simulation=wire::SimulationMode::Realtime;
    options.headless=options.validate=options.noCapture=options.profile=true;
    options.interpolatePhysics=true;
    options.paused=!queueStall;
    options.pad=options.fluid=mixed;
    options.cpu=cpu;
    options.rate=120;
    options.app=root;
    options.ir=root/"authoring/studio.ir.json";
    options.spv=root/"spv";
    options.extent={320,180};
    Jobs jobs(2);
    StepGate gate,focus;
    std::atomic_uint delayed{};
    Clock::time_point delayEnd{};
    Signal signal(vk);
    uint64_t frame=0,retired=0,draws=0,markers=0,captures=0;
    SceneRenderer renderer(vk,options.extent,512);
    renderer.setTimingSink([&](const RenderTiming& row){
        ensure(row.draws>0,"A completed slot has no GPU draws");
        ++retired;
        draws+=row.draws;
    });
    auto active=std::make_unique<Session>(vk,renderer,options,jobs);
    auto& s=*active;
    ensure(s.solver&&s.realtime&&s.epoch==1,"Expected independent realtime writer");
    ensure((s.physicsStats().prewarmSteps!=0)==!cpu,"Unexpected live device preparation");
    // Exercise transfer across skipped ticks without modifying any asset.
    s.sequence.markers={{2./120.,"first",false,true},{6./120.,"second",true,true},{8./120.,"third",false,true}};
    s.realtime->start([&](const auto& step){
        gate.observe(step);
        return step.tick==8?gpu::TimelinePoint{signal.timeline,1}:gpu::TimelinePoint{};
    });
    uint64_t sequence{},held=0;
    double longest{};
    int64_t requestNs{};
    auto display=[&](uint64_t limit,DelayedQueue* stall=nullptr){
        const auto slot=uint32_t(frame%Frames);
        ensure(renderer.begin(slot),"Cannot open realtime slot");
        FrameCost costs;
        auto m=s.pipeline.begin(frame,&costs);
        Inputs inputs;
        const auto t=inputs.desktop.timestamp=double(limit)/options.rate;
        auto draw=s.frame(StepWindow::sample(t,options.rate),inputs,m,16.f/9.f,nullptr);
        const auto epoch=s.epoch;
        ensure(s.shown.matches(s.objects->world(),s.epoch,draw.simulation)&&
               !s.shown.matches(s.objects->world(),s.epoch+1,draw.simulation)&&
               !s.shown.matches(s.objects->world()+1,s.epoch,draw.simulation),"Wrong realtime snapshot identity");
        ensure(m.tick==draw.physics.tick&&m.tick==s.shown.tick&&m.tick<=limit&&
               draw.version==((epoch<<40)|frame),"Realtime draw has mixed clocks");
        ensure(draw.simulation&&draw.simulation->owns(draw.physics)&&
               draw.simulation->sequence==costs.simulation.sequence&&
               draw.simulation->world==costs.simulation.world&&costs.realtime.active,
               "Realtime sample or telemetry did not follow the lease");
        ensure(draw.simulation->ready.query(vk.dev)==VK_SUCCESS||!draw.simulation->ready,
               "Pending publication reached graphics");
        if(draw.previous)ensure(draw.previous.canBlendTo(draw.simulation),"Invalid realtime pair");
        sequence=draw.simulation->sequence;
        for(size_t i=0;i<s.shown.events.count;++i){
            const auto& e=s.shown.events.items[i];
            ensure(e.epoch==epoch&&e.tick<=m.tick,"Future event in held display");
            if(e.type==EventType::Marker){
                ensure(e.value==markers,"Replayed or reordered marker");
                ++markers;
            }
        }
        s.shown.events.count=0;
        captures+=std::exchange(s.shown.feedback.capture,false);
        ReadRequest request;
        request.version=draw.version;
        if(stall)stall->hold();
        s.submit(m,{},inputs,{slot,draw,{},request});
        ensure(!s.pipeline.ready()&&costs.realtime.drawEndNs>=costs.realtime.drawBeginNs&&
               costs.realtime.drawBeginNs>0,"Realtime draw used a join receipt");
        if(requestNs&&m.tick==5){
            const auto& r=costs.realtime;
            ensure(requestNs<=r.beginNs&&r.beginNs<=r.endNs&&r.endNs<=r.drawBeginNs,
                   "Resume selected an unexpected receipt");
            std::cout<<"focus_request_ms="<<double(r.beginNs-requestNs)/1.e6
                     <<" solve_and_signal_ms="<<double(r.endNs-r.beginNs)/1.e6
                     <<" signal_ms="<<r.signalMs<<" sdk_wait_ms="<<costs.total.sdkWaitMs
                     <<" submit_ms="<<costs.total.queueSubmitMs
                     <<" delivery_ms="<<double(r.drawBeginNs-r.endNs)/1.e6
                     <<" record_ms="<<double(r.drawEndNs-r.drawBeginNs)/1.e6<<'\n';
            requestNs=0;
        }
        longest=std::max(longest,costs.realtime.acquireMs);
        held+=costs.simulation.reused;
        std::cout<<"rt_frame="<<frame<<" epoch="<<epoch<<" limit="<<limit<<" tick="<<m.tick
                 <<" sequence="<<sequence<<" acquire_ms="<<costs.realtime.acquireMs
                 <<" lag="<<costs.realtime.lag<<" reuse="<<costs.simulation.reused<<'\n';
        ++frame;
        return m.tick;
    };

    ensure(display(0)==0,"Bad boot clock");
    display(4);
    gate.wait(4);
    auto pinned=s.stream->latest();
    ensure(pinned&&pinned->state.tick==3,"Missing completed tick before delay");
    const auto before=snapshotBytes(vk,pinned,mixed);
    if(queueStall)ensure(!options.paused,"Stall control must run on the playing clock");
    const bool separate=vk.producerQueue()!=vk.queue;
    ensure(pinned->queue==vk.producerQueue()&&pinned->queueFamily==vk.family,
           "Published queue differs from the selected writer");
    DelayedQueue producer{vk};
    std::promise<void> consumed;
    std::future<bool> valve;
    uint64_t queued=0;
    if(queueStall){
        producer.hold(true);
        const auto calls=s.solver->profiledQueueCalls();
        gate.release(4);
        const auto cutoff=Clock::now()+std::chrono::seconds(2);
        while(s.solver->profiledQueueCalls()==calls){
            ensure(Clock::now()<cutoff,"Missing SDK submission behind producer wait");
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
        queued=s.solver->profiledQueueCalls()-calls;
        ensure(queued&&vkGetFenceStatus(vk.dev,producer.fence)==VK_NOT_READY,
               "Gate completed before the stale display began");
        // The watchdog must release the queue even if rendering throws or
        // the shared queue cannot complete its first display.
        valve=std::async(std::launch::async,[&]{
            const auto result=consumed.get_future().wait_for(std::chrono::milliseconds(700));
            const auto status=vkGetFenceStatus(vk.dev,producer.fence);
            STUDIO_VK(producer.release());
            ensure(status==VK_NOT_READY,"Early or failed gate fence");
            return result==std::future_status::ready;
        });
    }
    uint32_t completed=0,attempted=0;
    const auto first=Clock::now();
    for(unsigned i=0;i<8;++i){
        std::this_thread::sleep_until(first+std::chrono::microseconds(11111*i));
        ++attempted;
        const auto slotStarted=Clock::now();
        const auto issued=vk.latest();
        ensure(display(4+i)==3&&sequence==pinned->sequence,"Displayed partial or advanced sample");
        if(queueStall){
            renderer.flush();
            ensure(retired==frame&&vk.latest()==issued+1,"Missing or duplicate stereo render");
            const auto status=vkGetFenceStatus(vk.dev,producer.fence);
            ensure(status==VK_NOT_READY||status==VK_SUCCESS,"Failed producer fence status");
            std::cout<<"solver_frame frame="<<frame-1<<" point="<<vk.latest()<<" tick="<<s.shown.tick
                     <<" sequence="<<sequence<<" pending="<<(status==VK_NOT_READY)
                     <<" wall_ms="<<millis(slotStarted)<<'\n';
            if(status!=VK_NOT_READY)break;
        }
        ++completed;
    }
    renderer.flush();
    ensure(retired==frame&&markers==1&&captures==1&&s.shown.totals.steps==3,
           "Display completion, state or event delivery changed during solver stall");
    const double wall=millis(first);
    if(completed==8){
        ensure(held>=7,"Too few retained samples");
        ensure(snapshotBytes(vk,pinned,mixed)==before,"Held device ranges were overwritten");
    }
    if(queueStall){
        consumed.set_value();
        const bool early=valve.get();
        std::cout<<"solver_gate split="<<separate<<" mixed="<<mixed<<" producer_family="<<pinned->queueFamily
                 <<" queued_sdk_calls="<<queued<<" attempted="<<attempted<<" old_completed="<<completed
                 <<" display_ahead="<<early<<" bytes="<<before.size()<<" duration_ms="<<wall
                 <<" retained_tick="<<pinned->state.tick<<'\n';
        ensure(early==(completed==8)&&early==separate,"Unexpected graphics progress behind a solver wait");
    }else gate.release(4);
    display(12);
    const auto limit=Clock::now()+std::chrono::seconds(5);
    while(s.stream->latest()->state.tick<8){
        ensure(Clock::now()<limit,"Did not reach publication dependency");
        std::this_thread::yield();
    }
    const gpu::TimelinePoint pending{signal.timeline,1};
    const auto stalled=Clock::now();
    for(unsigned i=0;i<8;++i){
        std::this_thread::sleep_until(stalled+std::chrono::microseconds(11111*i));
        ensure(display(12)==7&&s.shown.totals.steps==7&&markers==2&&captures==2,
               "Incomplete GPU publication leaked a level or edge");
    }
    renderer.flush();
    ensure(retired==frame&&pending.query(vk.dev)==VK_NOT_READY,
           "Renderer waited on an unrelated signal");
    const auto deviceWall=millis(stalled);
    signal.release();
    gate.wait(12);
    ensure(display(12)==11&&s.shown.totals.steps==11&&markers==3&&captures==3,
           "Recovery missed fixed ticks, capture or marker");
    ensure(snapshotBytes(vk,pinned,mixed)==before,"Later solve damaged retained state");
    renderer.flush();
    const auto old=s.epoch;
    // Keep reset and the final delayed graphics reader independent of
    // autonomous work submitted by the replacement world.
    options.paused=true;
    s.reset(); // must wake a cooperative solver and release old receipts
    ensure(s.epoch==old+1&&s.realtime&&s.shown.tick==0&&s.stream->latest()->world!=pinned->world,
           "Reset did not replace externally held world");
    if(!queueStall)s.realtime->start([&](const auto& step){
        if(step.tick==4)focus.observe(step);
        if(step.tick>=6&&step.tick<=45){
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            if(step.tick==45)delayEnd=Clock::now();
            ++delayed;
        }
        return gpu::TimelinePoint{};
    });
    markers=0;
    ensure(display(0)==0&&snapshotBytes(vk,pinned,mixed)==before,"Reset displayed a retired epoch");
    if(!queueStall){
        using namespace std::chrono_literals;
        const auto priorSteps=s.shown.totals.steps; // cumulative across a world reset
        // The replacement world has its own input queue. Stall its writer,
        // then lose focus immediately after more than a full FIFO of frames.
        display(4);
        focus.wait(4);
        options.paused=false;
        const auto start=Clock::now();
        for(unsigned i=0;i<72;++i)
            ensure(display(4)==3,"Burst consumed an incomplete version");
        const auto beforePause=s.realtime->stats().backpressure;
        s.suspend();
        const auto paused=Clock::now();
        s.suspend();
        const auto pressure=s.realtime->stats().backpressure;
        focus.release(4);
        renderer.flush();
        const auto end=Clock::now()+5s;
        while(s.stream->latest()->state.tick<4){
            ensure(Clock::now()<end,"Paused writer never finished its accepted step");
            std::this_thread::yield();
        }
        const auto reached=Clock::now();
        std::this_thread::sleep_for(longFocus?60s:1s); // no event pump or new observation
        ensure(s.stream->latest()->state.tick==4,"Queue pressure lost the final suspend");
        ensure(beforePause&&pressure==beforePause+1,"Repeated suspend or untested queue pressure");
        options.paused=true;
        const auto reenter=Clock::now();
        ensure(display(4)==4,"Failed to select last completed sample on resume");
        const auto resume=Clock::now();
        requestNs=RealtimeCost::stamp(resume);
        while(display(5)!=5)ensure(Clock::now()-resume<5s,"Resume missed next eligible sample");
        std::cout<<"focus_burst=72 pressure="<<pressure<<" burst_ms="<<millis(start,paused)
                 <<" paused_ms="<<millis(reached,reenter)<<" first_frame_ms="<<millis(reenter,resume)
                 <<" resume_ms="<<millis(resume)
                 <<" tick="<<s.shown.tick<<'\n';
        // Inject consecutive slow steps at the writer boundary, not a
        // device hang. Keep real solves, leased reads, events and draws.
        options.paused=false;
        const auto run=Clock::now();
        const auto completedBefore=retired;
        uint64_t maxLag{},repeated{},recovered{},prior=5,visible{},slowDraws{};
        for(unsigned i=0;;++i){
            std::this_thread::sleep_until(run+std::chrono::microseconds(1'000'000ull*i/90));
            const auto elapsed=millis(run);
            ensure(elapsed<8000.,"Cannot catch up after sustained delayed solves");
            const auto due=5+timeTick(elapsed*.001,options.rate);
            const auto tick=display(due);
            ensure(tick>=prior&&s.shown.totals.steps==priorSteps+tick,"Late writer lost or replayed a simulation step");
            ++visible;
            maxLag=std::max(maxLag,due-tick);
            repeated+=tick==prior;
            prior=tick;
            if(delayed.load()<40)slowDraws=retired-completedBefore;
            if(tick>=45&&due-tick<=1){recovered=tick;break;}
        }
        auto catchup=Clock::now();
        s.suspend();
        options.paused=true;
        renderer.flush();
        ensure(delayed.load()==40&&slowDraws>0&&retired==frame&&maxLag>1&&repeated&&markers==3,
               "Missing overlap, accumulated lag, markers or eventual delivery");
        std::cout<<"sustained_slow_steps="<<delayed.load()<<" frames="<<visible
                 <<" during_delay="<<slowDraws<<" repeats="<<repeated<<" max_lag_ticks="<<maxLag
                 <<" recovered_tick="<<recovered<<" recovery_ms="<<millis(delayEnd,catchup)
                 <<" total_ms="<<millis(run,catchup)<<'\n';
        ensure(!s.shown.events.missed&&snapshotBytes(vk,pinned,mixed)==before,"Focus changed retained state");
        markers=0;
    }
    s.open(options.ir);
    ensure(s.epoch==old+2&&display(0)==0,"Reload reused the old solver sample");
    pinned.reset();
    renderer.flush();
    DelayedQueue late{vk};
    display(0,&late);
    s.stopRealtime();
    ensure(!s.physicsStats().errors&&!s.shown.events.missed,"Bad realtime retirement");
    ensure(retired+1==frame&&s.stream->stats().pinned==1,"Renderer did not retain the final physics read");
    std::promise<void> destroyed;
    auto release=std::async(std::launch::async,[&]{
        const bool clean=destroyed.get_future().wait_for(std::chrono::seconds(1))==std::future_status::ready;
        const auto status=vkGetFenceStatus(vk.dev,late.fence);
        STUDIO_VK(late.release());
        return clean&&status==VK_NOT_READY;
    });
    const auto shutdown=Clock::now();
    active.reset(); // only the submitted renderer frame owns the old store and SDK now
    const auto elapsed=millis(shutdown);
    destroyed.set_value();
    const bool early=release.get();
    renderer.flush();
    std::cout<<"shutdown_ms="<<elapsed<<" released_before_gpu="<<early<<'\n';
    ensure(early&&retired==frame,"Session waited for a retained graphics reader");
    std::cout<<"realtime_draws="<<draws<<" retired="<<retired<<" blocked_frames="<<8+completed<<" stall_ms="<<wall<<" pending_ms="<<deviceWall
             <<" longest_acquire_ms="<<longest<<" reset_reload=1\n";
}

Program inactiveProgram(const fs::path& path){
    auto raw=StudioSource::exportDocument(Program::read(path));
    auto& world=raw.at("world");
    world["physics"]=nlohmann::json::object();
    world["instances"]=nlohmann::json::array({world.at("instances").at(0)});
    world["forces"]=nlohmann::json::array();
    world.erase("lights");
    world.erase("drives");
    raw["on"]=nlohmann::json::array();
    return Program::decode(path,raw.dump());
}

#if defined(_WIN32)
// The ordinary player does not own an explicit root SDK handle. Exercise
// its actual cold-to-hot transitions with a reader spanning scene changes.
void providerSwitch(Device& vk,const fs::path& root,bool missing){
    auto module=[] {return GetModuleHandleW(L"studio_physx.dll")!=nullptr;};
    auto sdk=[] {return GetModuleHandleW(L"PhysX_64.dll")||GetModuleHandleW(L"PhysXCooking_64.dll")||
                       GetModuleHandleW(L"PhysXFoundation_64.dll")||GetModuleHandleW(L"PhysXCommon_64.dll");};
    Options options;
    options.headless=options.validate=options.noCapture=options.profile=true;
    options.app=root;
    options.ir=root/"authoring/studio.ir.json";
    options.spv=root/"spv";
    options.extent={320,180};
    Jobs jobs(0);
    SceneRenderer renderer(vk,options.extent,512);
    Session s(vk,renderer,options,jobs,{},inactiveProgram(options.ir));
    ensure(!s.solver&&!s.stream&&!module()&&!sdk(),"Inactive startup admitted the provider");
    if(missing){
        for(unsigned i=0;i<2;++i){
            const auto epoch=s.epoch;
            const auto* active=s.objects.get();
            bool rejected=false;
            try{s.open(options.ir);}
            catch(const std::exception& e){
                std::cout<<"provider rejection="<<e.what()<<'\n';
                rejected=std::string_view(e.what()).contains("Cannot load solver provider");
            }
            ensure(rejected&&s.epoch==epoch&&s.objects.get()==active&&!s.solver&&!s.stream&&!module()&&!sdk(),
                   "Failed admission mutated the inactive world or leaked a module");
            s.reset();
            ensure(s.epoch==epoch+1&&!s.solver&&!s.stream,"Cannot continue the previous world");
        }
        return;
    }
    auto active=[&] {
        const auto before=s.epoch;
        s.open(options.ir);
        ensure(s.epoch==before+1&&s.solver&&s.stream&&!s.shown.tick&&sdk(),
               "Activation lost the initial physical state");
#if defined(STUDIO_SOLVER_MODULE)
        ensure(module(),"No active module");
#endif
    };
    auto dormant=[&] {
        const auto before=s.epoch;
        s.open(options.ir,inactiveProgram(options.ir));
        ensure(s.epoch==before+1&&!s.solver&&!s.stream&&!s.realtime&&!s.shown.tick,
               "Disabled scene retained its solver");
    };
    active();
    auto read=s.stream->latest();
    const auto original=snapshotBytes(vk,read);
    dormant();
#if defined(STUDIO_SOLVER_MODULE)
    ensure(module(),"A reader lost its solver code during retirement");
#endif
    active();
    ensure(s.stream->latest()->world!=read->world,"Reactivation crossed the retained world identity");
    dormant();
    ensure(snapshotBytes(vk,read)==original,"New activation overwrote a retired snapshot");
    read.reset();
    ensure(!module(),"Provider survived its final reader");
    active();
    dormant();
    ensure(!module(),"Provider survived an unpinned deactivation");
    std::cout<<"provider_switch=3 epochs="<<s.epoch<<" retained_bytes="<<original.size()<<'\n';
}
#endif

struct Retired {
    PhysicsRead sample;
    std::vector<std::byte> pose;
};

Retired exercise(Device& vk,const fs::path& root,bool cpu){
    Options options;
    options.headless=options.validate=options.noCapture=options.profile=true;
    options.cpu=cpu;
    options.pipelineSimulation=options.interpolatePhysics=true;
    options.app=root;
    options.ir=root/"authoring/studio.ir.json";
    options.spv=root/"spv";
    options.extent={320,180};
    Jobs jobs(0);
    SceneRenderer renderer(vk,options.extent,512);
    PhysicsSdk sdk;
    Session s(vk,renderer,options,jobs,sdk);
    ensure(s.solver && s.stream && s.epoch==1,"No initial world");
    for(int workers:{0,2})for(bool profile:{false,true})failedLease(*s.stream,workers,profile);
    auto display=[&](uint64_t frame,double t,std::optional<double> next={}){
        const auto slot=uint32_t(frame%Frames);
        ensure(renderer.begin(slot),"Cannot open display slot");
        FrameCost costs;
        const bool receipt=s.pipeline.ready();
        auto m=s.pipeline.begin(frame,&costs);
        ensure(costs.pipeline.received==receipt,"Invalid fixed-step receipt provenance");
        Inputs inputs;
        inputs.desktop.timestamp=t;
        auto draw=s.frame(StepWindow::sample(t,options.rate),inputs,m,16.f/9.f,nullptr);
        const auto publication=s.shown.version;
        ensure(s.shown.matches(s.objects->world(),s.epoch,draw.simulation)&&
               !s.shown.matches(s.objects->world(),s.epoch,{}),"Wrong fixed snapshot identity");
        const auto tick=timeTick(t,options.rate);
        ensure(s.shown.tick==tick&&s.solver->state().tick==tick&&draw.physics.tick==tick,"Display/simulation clock split");
        ensure(draw.version==((s.epoch<<40)|frame),"Stale display epoch");
        ensure(draw.simulation&&costs.simulation.world==draw.simulation->world&&costs.simulation.world,
               "World identity is missing from delayed measurement");
        ReadRequest request;
        request.version=draw.version;
        if(frame==0){
            auto reject=[&](const DrawState& input,std::string_view message){
                try{(void)renderer.prepare(slot,s.cast.members,input);}
                catch(const std::exception& e){if(std::string_view(e.what()).find(message)!=std::string_view::npos)return;}
                throw std::runtime_error("Invalid physics bindings escaped preparation");
            };
            auto invalid=draw;
            invalid.simulation.reset();
            invalid.previous.reset();
            reject(invalid,"Physical buffers require a live simulation publication");
            invalid=draw;
            invalid.physics.gpu.bytes-=4;
            reject(invalid,"Draw does not match its simulation sample");
        }
        const auto pins=draw.previous?2u:1u;
        ensure(s.stream->stats().pinned>=pins,"Missing source publication");
        DelayedQueue delay{vk};
        if(frame==1)delay.hold();
        s.submit(m,next.transform([&](double at){return StepWindow::sample(at,options.rate);}),
                 inputs,{slot,draw,{},request});
        ensure(!draw.simulation&&!draw.previous,"Upload did not transfer presentation leases");
        ensure(s.pipeline.ready()==bool(next),"Missing or stale cross-frame publication");
        ensure(s.shown.version==publication&&s.shown.tick==tick&&s.state.tick==tick&&draw.physics.tick==tick,
               "Next simulation overwrote the displayed snapshot before it was consumed");
        ensure(s.stream->stats().pinned>=pins,"Renderer released unfinished reads");
        if(frame==1){
            ensure(pins==2&&s.stream->stats().pinned==2,"Expected both interpolation endpoints in flight");
            ensure(vkGetFenceStatus(vk.dev,delay.fence)==VK_NOT_READY,"Render did not reach a pending queue");
            ensure(s.stream->reset(s.cfg)==PhysicsCommitStatus::ReaderPressure,
                   "World was reset before the renderer's completion");
            STUDIO_VK(delay.release());
            std::cout<<"delayed GPU publications="<<pins<<'\n';
        }
        return m.version;
    };
    auto install=[&](bool reject,bool dormant=false){
        auto program=dormant?inactiveProgram(options.ir):Program::read(options.ir);
        auto sequence=Sequence::read(program);
        auto prepared=entities::Candidate::build(options.ir,program,s.imports());
        // The first upload cannot be an alias of the second. Changing only
        // the prepared binding reaches SkinUpload validation in SceneRenderer::load.
        if(reject)prepared->cast.members.front().source=UINT32_MAX;
        s.install(options.ir,std::move(program),std::move(sequence),Clock::now(),std::move(prepared));
    };
    auto reject=[&]{
        const auto before=s.solver->state();
        const auto displayed=s.shown.tick;
        ensure(s.state.tick==displayed&&(!s.pipeline.ready()?before.tick==displayed:before.tick>displayed),
               "Invalid displayed or provisional clock before rejecting activation");
        const auto* active=s.solver;
        const auto* entities=s.objects.get();
        const auto epoch=s.epoch;
        const auto sequence=s.stream?s.stream->latest()->sequence:0;
        const auto pinned=s.stream->stats().pinned;
        const auto retired=renderer.lastTiming().frame;
        bool reached=false;
        try{install(true);}
        catch(const std::exception& e){
            std::cout<<"activation error="<<e.what()<<'\n';
            reached=std::string_view(e.what()).find("Invalid mesh alias")!=std::string_view::npos;
        }
        ensure(s.solver,"Lost the running world");
        const auto& after=s.solver->state();
        std::cout<<"active tick="<<before.tick<<" -> "<<after.tick<<" generation="<<before.generation
                 <<" -> "<<after.generation<<" session="<<s.shown.tick<<" epoch="<<s.epoch<<'\n';
        ensure(reached,"Did not reach the intended post-physics rejection");
        ensure(s.solver==active&&s.objects.get()==entities&&s.epoch==epoch&&s.shown.tick==displayed&&s.state.tick==displayed&&
               after.tick==before.tick&&after.generation==before.generation&&after.gpu.buffer==before.gpu.buffer&&
               after.hand.position==before.hand.position&&after.prop.position==before.prop.position,
               "Failed activation changed the running world");
        ensure(s.stream->latest()->sequence==sequence,"Failed activation republished a world");
        ensure(renderer.lastTiming().frame==retired&&s.stream->stats().pinned==pinned,
               "Rejected candidate drained the active frame or leaked a new reader");
    };
    display(0,.125);
    renderer.flush();
    ensure(!s.stream->stats().pinned,"Initial submission did not retire");
    const auto version=display(1,.141);
    reject();
    ensure(s.stream->stats().pinned==2&&renderer.lastTiming().frame==0,"Rejected candidate released a pending pair");
    ensure(renderer.begin(1%Frames)&&renderer.lastTiming().frame==1&&renderer.lastTiming().draws>0,
           "Frame reuse did not retire work on the old world");
    ensure(!s.stream->stats().pinned,"Pending render reads leaked on failure");
    ensure(display(2,.15)==version+1,"Timeline skipped after activation failure");

    PhysicsRead retained;
    std::vector<std::byte> bytes;
    if(s.stream){
        retained=s.stream->latest();
        bytes=snapshotBytes(vk,retained);
        reject();
        ensure(renderer.begin(2%Frames)&&renderer.lastTiming().frame==2,"Failed to retire second frame after rejection");
        ensure(s.stream->stats().pinned==1&&snapshotBytes(vk,retained)==bytes,
               "Failed activation invalidated an external reader");
    }
    const auto epoch=s.epoch;
    install(false);
    ensure(s.epoch==epoch+1 && !s.shown.tick && !s.solver->state().tick,"Replacement started with stale clocks");
    if(retained)ensure(s.stream->latest()->world!=retained->world,"Reused a retired world identity");
    display(3,.025);
    display(4,.034);
    renderer.flush();
    if(retained){
        ensure(snapshotBytes(vk,retained)==bytes && retained->state.tick==18,"Replacement overwrote an old lease");
        ensure(!s.stream->stats().pinned,"Display retained a completed pair");
        install(false,true);
        ensure(!s.solver && !s.stream && !s.shown.tick,"Dormant program kept a live solver");
        install(false);
        ensure(s.solver && s.stream && !s.shown.tick,"Cannot reactivate with a retired reader");
        display(5,.05);
        renderer.flush();
        ensure(snapshotBytes(vk,retained)==bytes,"Reactivation changed the retired world");
        auto pinned=s.stream->latest();
        auto last=snapshotBytes(vk,pinned);
        s.reset();
        ensure(!s.shown.tick&&s.stream->latest()->world!=pinned->world,"Reset wrote to a pinned solver");
        display(6,.017);
        renderer.flush();
        ensure(snapshotBytes(vk,pinned)==last,"Reset changed old data");

        // A completed next step can coexist with a frame being retired.
        // Rejecting a candidate must leave the receipt and epoch consumable.
        display(7,.033,.05);
        renderer.flush();
        ensure(s.stream->stats().pinned==1,"Missing provisional read after display retirement");
        const auto previous=s.shown.totals.steps;
        const auto advanced=s.solver->state().tick-s.shown.tick;
        ensure(advanced>0,"No provisional work to verify");
        reject();
        ensure(s.pipeline.ready()&&s.stream->stats().pinned==1,"Rejected activation discarded the active receipt");
        display(8,.05);
        renderer.flush();
        ensure(s.shown.totals.steps==previous+advanced&&!s.stream->stats().pinned,"Recomputed a completed step after rejection");

        // Committing an activation invalidates the previous epoch's receipt.
        display(9,.066,.080);
        install(false);
        ensure(!s.pipeline.ready()&&!s.shown.tick,"Replacement kept an earlier simulation receipt");
        display(10,.025,.042);
        renderer.flush();
        ensure(s.stream->stats().pinned==1,"Missing provisional read before reset");

        // Our own unused receipt must not trigger the external-reader path.
        const auto local=s.stream->latest()->world;
        s.reset();
        ensure(!s.pipeline.ready()&&!s.shown.tick&&!s.stream->stats().pinned&&s.stream->latest()->world==local,
               "Session reset retained an old receipt or replaced an unshared world");
        display(11,.017,.034);
        renderer.flush();
        auto pending=s.stream->latest();
        const auto prior=snapshotBytes(vk,pending);
        s.reset();
        ensure(!s.pipeline.ready()&&!s.shown.tick&&s.stream->latest()->world!=pending->world&&
               snapshotBytes(vk,pending)==prior,"Session reset damaged an independently held publication");
        display(12,.018);
        renderer.flush();
        ensure(!s.stream->stats().pinned,"New world retained a cancelled simulation batch");
    }
    ensure(s.physicsStats().errors==0,"Active SDK errors");
    return {std::move(retained),std::move(bytes)};
}
}
int main(int argc,char** argv) try {
    if(argc<2||argc>3)throw std::invalid_argument("Pass the content root and optional activation mode");
    const auto mode=argc>2?std::string_view(argv[2]):std::string_view{};
    const bool cycle=mode=="--retire";
    const bool provider=mode=="--provider-switch"||mode=="--provider-reject";
    const bool longFocus=mode=="--live-extended";
    const bool peer=mode=="--stall-peer"||mode=="--stall-peer_mixed";
    const bool stall=peer||mode=="--stall-shared"||mode=="--stall-shared_mixed";
    const bool focusPeer=mode=="--live-peer"||longFocus;
    const bool live=mode=="--live"||mode=="--live-cpu"||stall||focusPeer;
    if(!mode.empty()&&mode!="--cpu"&&!cycle&&!live&&!provider)throw std::invalid_argument("Invalid activation mode");
    studio::Device vk;
    vk.init({},true,UINT32_MAX,14,false,peer||focusPeer);
    if((peer||focusPeer)&&vk.producerQueue()==vk.queue){
        std::cout<<"No second queue in the graphics family\n";
        vk.destroy();
        return 77;
    }
    Retired retired;
#if defined(_WIN32)
    if(provider)providerSwitch(vk,argv[1],mode=="--provider-reject");
    else
#endif
    if(cycle)retireCycle(vk,argv[1]);
    else if(live)realtimePlayback(vk,argv[1],mode=="--live-cpu",stall,mode.ends_with("_mixed"),longFocus);
    else retired=exercise(vk,argv[1],mode=="--cpu");
    if(retired.sample){
        // The session, scheduler, renderer and root SDK handle are already
        // destroyed. The Vulkan device and queue owner still exist.
        studio::ensure(snapshotBytes(vk,retired.sample)==retired.pose,"Session shutdown released old data");
        retired.sample.reset();
    }
    if(!provider){ studio::PhysicsSdk restarted; } // last read must have released the Foundation
    vk.destroy();
    studio::ensure(!vk.validationErrors&&!vk.validationWarnings,"Vulkan diagnostics during activation");
    std::cout<<"PASS activation mode="<<(mode.empty()?"device":mode)<<" retained_bytes="<<retired.pose.size()<<'\n';
    return 0;
}catch(const std::exception& e){
    std::cerr<<"FAIL "<<e.what()<<'\n';
    return 1;
}
