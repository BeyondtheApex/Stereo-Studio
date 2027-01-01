#include "bridge/scene/OutputClock.hpp"
#include "runtime/Playback.hpp"
#include <cmath>
#include <iostream>

namespace {
using namespace studio;

void testClock(){
    Options options;
    Sequence sequence;
    options.photos="unused";
    options.photoHz=15;
    options.seek=.037;
    OutputClock clock(options,sequence);
    FrameCost cost;
    Measure m;m.costs=&cost;
    bool key{},event{};
    CaptureOutputs outputs{};
    auto sample=[&](OutputClock& source,double t,bool recording=false,bool authored=false){
        m.frame=m.presentation;
        m.sampleSeconds=t;m.displaySeconds=t+.11;
        m.inputSeconds=t-.005;m.animationSeconds=t*2;
        m.version=(3ull<<40)+m.frame;
        m.tick=timeTick(t,120);m.simulationSeconds=double(m.tick)/120;
        auto r=source.sample(m,outputs,false,authored,{key,event,recording});
        ++m.presentation;
        return r;
    };
    for(uint32_t i=0;i<90000;++i){
        const double t=options.seek+double(i)/90;
        auto request=sample(clock,t);
        ensure(request.photo==(i%6==0),"Camera deadlines drifted during uninterrupted playback");
        ensure(bool(cost.cadence)==request.photo,"Stale periodic receipt");
        if(request.photo){
            ensure(cost.cadence.cycle==1&&cost.cadence.ordinal==i/6&&cost.cadence.rate==15&&
                   !cost.cadence.skipped&&cost.cadence.delay<1.e-8,"Invalid periodic receipt");
            const auto& stamp=request.timing;
            ensure(stamp.physicsTick==m.tick&&stamp.simulationSeconds==m.simulationSeconds&&
                   stamp.inputSeconds==m.inputSeconds&&stamp.animationSeconds==m.animationSeconds&&
                   stamp.sampleSeconds==t&&stamp.displaySeconds==m.displaySeconds&&!stamp.predictedDisplayNs&&
                   request.version==m.version&&request.id==m.frame,"Inconsistent capture clocks");
        }
    }
    ensure(!clock.skipped&&clock.requests==15000&&clock.maxDelaySeconds<1.e-8,"Unstable periodic count");
    clock.seek(0);
    ensure(sample(clock,0).photo&&!sample(clock,0).photo,"Pause or seek retriggered a shutter");
    ensure(sample(clock,.205).photo&&clock.skipped==2&&std::abs(clock.maxDelaySeconds-.005)<1.e-8,
           "A delayed display fabricated old snapshots or lost skipped deadlines");
    ensure(cost.cadence.cycle==2&&cost.cadence.ordinal==3&&cost.cadence.skipped==2,
           "Periodic restart omitted skipped deadlines");
    key=event=true;
    ensure(sample(clock,4./15).photo&&!key&&!event&&clock.actions==1&&clock.keyPresses==1&&
           cost.cameraKey&&cost.cameraAction&&cost.cadence.ordinal==4&&clock.requests==15003,"Coincident triggers were not coalesced");
    options.noCapture=true;key=event=true;
    OutputClock disabled(options,sequence);
    ensure(!sample(disabled,0).photo&&!key&&!event,"Disabled camera retained a request");
    options.noCapture=false;options.photos.clear();options.photoHz=0;
    OutputClock manual(options,sequence);
    ensure(sample(manual,30,true).photo&&!sample(manual,30.01,true).photo&&
           !sample(manual,30.2).photo&&sample(manual,310,true).photo&&!manual.skipped,
           "Starting or resuming recording fabricated misses");
    key=true;m.predictedNs=227;
    auto shot=sample(manual,310.01);
    ensure(shot.photo&&shot.timing.predictedDisplayNs==227&&!shot.offscreenSample,"Lost XR prediction");
    options.photos="unused";options.photoWarmup=3;options.photoHz=15;
    OutputClock warm(options,sequence);
    m.presentation=0;
    ensure(!sample(warm,10).photo&&!sample(warm,10.1).photo&&!sample(warm,10.2).photo&&
           sample(warm,10.3).photo&&
           !warm.skipped,"Warmup counted as missed output");

    options.photoWarmup=0;options.exact=true;options.frames=50;
    OutputClock exact(options,sequence);
    m.presented=false;m.predictedNs=0;
    auto between=sample(exact,.2,false,true);
    ensure(exact.merge&&!exact.integrate&&between.photo&&between.offscreenSample&&
           !between.timing.displaySeconds&&!between.timing.predictedDisplayNs&&
           !sample(exact,.4).photo,"Offscreen camera reused a display deadline");
    sequence.shutter.taps.push_back({0.,1.});
    OutputClock exposure(options,sequence);
    key=true;
    auto integrated=sample(exposure,.5,false,true);
    ensure(exposure.integrate&&exposure.merge&&!integrated.photo&&integrated.timing.physicsTick==m.tick&&
           !key,"An authored exposure also requested a raw snapshot");
}
void independentStreams(){
    std::array<gpu::outputs::Stream,3> outputs{};
    outputs[0].frequencyHz=15;
    outputs[1].frequencyHz=24;
    outputs[2].frequencyHz=15;
    Options options;
    options.photos="unused";options.frames=91;options.fps=90;options.rate=120;
    Sequence sequence;
    OutputClock live(options,sequence,outputs);
    Measure m;
    bool key=false,event=false;
    for(uint64_t i=0;i<91;++i){
        m.frame=m.presentation=i;
        m.sampleSeconds=double(i)/90.;
        auto r=live.sample(m,{},i==90,false,{key,event});
        ensure(r.streams[0]==(i%6==0)&&r.streams[0]==r.streams[2]&&
               r.streams[1]==(!i||i*24/90!=(i-1)*24/90),"Live streams lost independent deadlines");
    }
    ensure(live.requested(0)==16&&live.requested(1)==25&&live.requested(2)==16&&
           live.requests==57&&!live.skipped,"Live count differs from its per-output receipts");
    options.exact=true;
    for(bool integrate:{false,true}){
        if(integrate)sequence.shutter.taps={{-.005,.25},{0.,.5},{.005,.25}};
        OutputClock clock(options,sequence,outputs);
        const auto start=Clock::now();
        PlaybackPlan playback{DisplaySource::Indexed,90,120,0,91};
        playback.forecast=true;
        PlaybackClock grid(playback,clock.plan(),sequence,start);
        uint32_t count[3]{},present=0,shared=0;
        double prior=-1;
        std::optional<double> expected;
        while(grid.more()){
            auto s=grid.admit(start,false,1.,{});
            ensure((!expected||s.time.at==*expected)&&s.time.at>prior+1.e-9&&s.display==present,
                   "Merged deadlines duplicated an instant or changed a forecast");
            prior=s.time.at;
            present+=s.present;
            shared+=s.outputs.count()==3;
            m.frame=s.frame;s.stamp(m);
            auto r=clock.sample(m,{},s.final,s.capture,{key,event},s.outputs);
            if(integrate){
                CaptureFrame frame{};
                frame.id=s.frame;frame.timeSeconds=s.time.at;
                frame.timing.physicsTick=0;frame.timing.animationSeconds=frame.timeSeconds;
                for(auto& op:grid.exposure(frame))if(op.complete){
                    const auto i=op.stream;
                    ensure(i<3&&std::abs(op.complete->timeSeconds-count[i]/outputs[i].frequencyHz)<1.e-9,
                           "Exposure retired against another stream's timestamp");
                    ++count[i];
                }
            }else for(uint32_t i=0;i<3;++i)if(r.streams.test(i)){
                ensure(std::abs(s.time.at-count[i]/outputs[i].frequencyHz)<1.e-9,
                       "Exact deadline snapped to a display");
                ++count[i];
            }
            if(auto next=grid.forecast())expected=next->at;
            else expected.reset();
            grid.submitted();
        }
        ensure(present==91&&shared==4&&count[0]==16&&count[1]==25&&count[2]==16&&
               clock.requests==57&&(!integrate||grid.issued()==57),"Merged shutter lost an encoder or advanced the display");
    }
}
void targetedStreams(){
    Options options;
    options.photos="unused";
    options.frames=13;
    options.fps=90;
    options.rate=120;
    wire::LaunchEvents events;
    events.sources.push_back({"flash",std::vector<uint32_t>{1,6,11},{}});
    events.sources.push_back({"meter",{},15.});
    options.eventSources=&events;
    std::array<gpu::outputs::Stream,3> streams{};
    streams[0].event="flash";streams[1].event="capture";streams[2].event="meter";
    Sequence sequence;
    sequence.markers.push_back({3./90,"slate",false,true});
    bool key=true,action=true;
    Measure m;
    m.presented=true;
    OutputClock live(options,sequence,streams);
    ensure(live.manual(),"Mixed scene lost its manual shutter");
    live.rebind(std::span{streams}.first<1>());
    ensure(!live.manual(),"All-named scene retained a manual shutter");
    live.rebind(streams);
    ensure(live.manual(),"Reconnection did not restore the manual shutter");
    auto first=live.sample(m,{},false,false,{key,action});
    ensure(!first.streams[0]&&first.streams[1]&&first.streams[2]&&!key&&!action,
           "Manual capture leaked into an indexed track");
    m.presentation=1;m.sampleSeconds=1./90;
    auto second=live.sample(m,{},false,false,{key,action});
    ensure(second.streams.count()==1&&second.streams[0],"Named event missed its display");
    options.exact=true;
    for(bool integrate:{false,true}){
        if(integrate)sequence.shutter.taps={{0.,1.}};
        OutputClock clock(options,sequence,streams);
        auto start=Clock::now();
        PlaybackClock grid({DisplaySource::Indexed,90,120,0,13},clock.plan(),sequence,start);
        std::array<std::vector<uint64_t>,3> shots;
        while(grid.more()){
            auto s=grid.admit(start,false,1.,{});
            m.frame=s.frame;s.stamp(m);
            auto request=clock.sample(m,{},s.final,s.capture,{key,action},s.outputs);
            ensure(s.present,"A marker created a spurious off-grid sample");
            if(integrate){
                CaptureFrame frame{};
                frame.id=s.frame;frame.timeSeconds=s.time.at;frame.timing=request.timing;
                for(auto& op:grid.exposure(frame))if(op.complete)shots.at(op.stream).push_back(op.complete->id);
            }else{
                for(size_t i=0;i<shots.size();++i)if(request.streams[i])shots[i].push_back(s.frame);
            }
            grid.submitted();
        }
        ensure(shots[0]==std::vector<uint64_t>{1,6,11}&&shots[1]==std::vector<uint64_t>{3,12}&&
               shots[2]==std::vector<uint64_t>{0,6,12}&&clock.requests==8,"A marker or final shot crossed tracks");
    }
}
} // namespace

int main()try{
    testClock();independentStreams();targetedStreams();
    std::cout<<"Camera clock, event and exact scheduling passed\n";
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
