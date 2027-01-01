#include "runtime/StudioSource.hpp"
#include "runtime/Sequence.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include "runtime/SimulationInput.hpp"
#include "runtime/Playback.hpp"
#include <cmath>
#include <nlohmann/json.hpp>
#include <iostream>
#include <stdexcept>

namespace {
using namespace studio;
void expect(bool ok,const char* message){
    if(!ok)throw std::runtime_error(message);
}
bool near(double t,double u){return std::abs(t-u)<1.e-8;}
void testCoalescedInput(){
    // Saturation may leave a release and the subsequent pressed level
    // in a single observation. Consume the edge once at an eligible tick.
    Sequence sequence;
    devices::Target authored{};
    InputHistory history;
    Inputs poll;
    auto& controller=poll.controller;
    controller.source=Owner::Controller;
    controller.hand=controller.grip=true;
    auto sample=[&](unsigned tick){
        poll.desktop.timestamp=controller.timestamp=double(tick)/120.;
        const auto w=history.begin(poll,1,true);
        const auto intent=history.fixed(w,sequence.controls,authored,controller.timestamp,nullptr);
        history.finish(w,true,nullptr);
        return intent;
    };
    expect(sample(1).grip,"Missing held controller input");
    poll.controllerRelease=controller.cancelled=true;
    const auto edge=sample(2);
    expect(!edge.grip&&edge.cancelled,"Coalesced controller release did not reach the solver");
    poll.controllerRelease=controller.cancelled=false;
    const auto next=sample(3);
    expect(next.grip&&!next.cancelled,"A controller cancellation was delivered more than once");
}
void testAnimationMaps(const char* path){
    using Json=nlohmann::json;
    auto ir=StudioSource::readDocument(path);
    const auto clockKeys=Json::parse(R"({"time":[{"at":0,"animation":0},{"at":1,"animation":2},
                           {"at":2,"animation":2},{"at":4,"animation":1}]})");
    ir["sequence"]=clockKeys;
    auto& cues=ir["sequence"]["markers"]=Json::array();
    auto decode=[&]{return Sequence::read(StudioSource::compile(path,ir));};
    auto reject=[&](auto&& operation,std::string_view fragment){
        try{operation();}
        catch(const std::invalid_argument& e){
            if(std::string_view(e.what()).contains(fragment))return;
            throw;
        }
        throw std::runtime_error("Unexpected animation contract admission");
    };
    // Unicode scalar count. No normalization and no UTF-16 or byte limits.
    auto repeat=[](const char* s,int n){
        std::string out;
        for(int i=0;i<n;++i)out+=s;
        return out;
    };
    for(const auto& s:{std::string(96,'a'),repeat("\xF0\x9F\x8C\x90",96),repeat("e\xCC\x81",48)}){
        cues={{{"at",.5},{"name",s}}};
        const auto k=decode();
        expect(k.markers.size()==1&&!k.markers[0].capture&&!k.markers[0].cut&&k.markers[0].name==s,
               "Marker spelling or defaults changed");
        cues[0]["name"]=s+"x";
        reject(decode,"markers[0].name");
    }
    cues={{{"at",.5},{"name","A"},{"capture",true}},{{"at",.5},{"name","B"},{"cut",true}}};
    auto seq=decode();
    expect(seq.duration==4&&seq.markers[0].capture&&seq.markers[1].cut,"Typed marker settings");
    cues[1]["slot"]=0;
    reject(decode,"markers[1].slot");
    cues[1].erase("slot");
    cues[1]["cut"]=1;
    reject(decode,"markers[1].cut");
    cues[1]["cut"]=false;cues[1]["name"]="A";
    reject(decode,"markers[1].name");
    auto readClock=[](const Json& owner,double duration,std::optional<double> parent={}){
        if(!parent)return AnimationClock::compile(owner.get<wire::SequenceInput>().time,duration);
        Json role={{"name","guest"},{"duration",duration},{"skeleton",Json::object()},{"tracks",Json::array()}};
        role.update(owner);
        return AnimationClock::compile(role.get<wire::RoleInput>().time,duration,parent);
    };
    const auto left=readClock(Json::parse(R"({"time":[{"at":0,"animation":2},
                    {"at":1,"animation":0},{"at":2,"animation":4}]})"),4,2);
    const auto right=readClock(Json::object(),1.5,2);
    for(int i=0;i<=400;++i){
        const double t=((i*139)%401)/100.;
        const double a=t<1?2*t:t<2?2:3-.5*t;
        expect(near(seq.animation(t),a)&&near(left.animation(a),a<1?2-2*a:4*a-4)&&
               near(right.animation(a),std::min(a,1.5)),"Composed hold, reversal, seek or independent clocks");
    }
    expect(seq.animation(-1)==0&&seq.animation(7)==1&&left.animation(3)==4,"End clamping");
    const auto turnaround=readClock(Json::parse(R"({"time":[{"at":0,"animation":1},
        {"at":0.002,"animation":0},{"at":0.004,"animation":2},{"at":0.006,"animation":1}]})"),2);
    const auto range=turnaround.range(0,1./120);
    expect(range.first==0&&range.second==2&&range==turnaround.range(1./120,0),
           "Direction missed a reversal inside one physics tick");
    expect(seq.range(1,2)==std::pair{2.,2.}&&right.range(1.5,-1)==std::pair{0.,1.5}&&
           left.range(.5,1.25)==std::pair{0.,1.},"Clock range included keys outside interval");
    auto broken=clockKeys;
    auto role=[&]{return readClock(broken,2,4);};
    broken["time"][2]["at"]=1;
    reject(role,"time[2].at");
    broken=clockKeys;
    broken["time"][3]["at"]=4.00001;
    reject(role,"time[3].at");
    broken=clockKeys;
    broken["time"][2]["animation"]=2.00001;
    reject(role,"time[2].animation");
    broken=clockKeys;
    broken["time"][1]["extra"]=0;
    reject(role,"time[1].extra");
    broken=clockKeys;
    auto& keys=broken["time"]=Json::array();
    for(uint32_t i=0;i<contract::maxActorTime;++i)
        keys.push_back({{"at",double(i)/contract::maxActorTime},{"animation",double(i%3)}});
    expect(role().map.size()==contract::maxActorTime,"Valid actor time budget");
    keys.push_back({{"at",1.},{"animation",0.}});
    reject(role,"time");
    expect(readClock(broken,2).map.size()==contract::maxActorTime+1,"Separate clock budgets");
    std::cout<<"clock_storage="<<sizeof(AnimationClock)<<" transport_storage="<<sizeof(Sequence)<<" mapped_samples=401\n";
}
template<class Test> void rejected(Test action){
    try{action();}
    catch(const std::exception&){return;}
    throw std::runtime_error("Invalid clock transition was accepted");
}

void testInterval(){
    using Mode=ExposurePlan::Mode;
    expect(displayCount(0,10,90)==900&&displayCount(0,10,24000./1001)==240&&
           displayCount(.3,.4,30)==3&&displayCount(0,1./144,144)==1,"Exclusive display range");
    rejected([]{displayCount(10,10,120);});
    rejected([]{displayCount(0,1,0);});
    rejected([]{displayCount(2,1,30);});
    Sequence seq;seq.duration=10;
    seq.markers={{.5,"before",false,true},{1.099,"later",false,true},{1.1,"end",false,true}};
    seq.shutter={-.03,.03,{{-.02,.5},{.02,.5}}};
    for(bool integrate:{false,true})for(bool forecasting:{false,true}){
        PlaybackClock clock({DisplaySource::Indexed,30,120,1,3,false,false,forecasting,false,1.1},
            {integrate?Mode::Integrate:Mode::Events,80,0,true},seq,{});
        unsigned shots=0,taps=0,shown=0,complete=0;
        std::optional<StepWindow> next;
        double last=-1;
        while(clock.more()){
            auto point=clock.admit({},false,10,{});
            const auto at=point.time.at;
            expect(at>=1&&at<1.1&&at>last&&point.frame<100&&(!next||*next==point.time),
                   "Shutter escaped range, reversed or ignored forecast");
            last=at;
            if(point.present)expect(near(at,1.+shown++/30.),"Offscreen exposure claimed a display");
            if(point.capture){
                expect(near(at,shots<8?1.+shots/80.:1.099),"Missing exposure after the last display");
                ++shots;
            }
            if(integrate){
                CaptureFrame f;f.id=point.frame;f.version=point.frame+1;f.timeSeconds=at;
                f.timing.animationSeconds=at;f.timing.physicsTick=point.time.tick;
                for(const auto& op:clock.exposure(f))if(op.complete){
                    ++complete;
                    for(auto& entry:op.complete->shutter->taps){
                        expect(entry.seconds>=1&&entry.seconds<1.1,"Tap outside range");
                        ++taps;
                    }
                }
            }
            next=clock.forecast();
            clock.submitted();
            expect(bool(next)==(forecasting&&clock.more()),"Incomplete camera lookahead");
        }
        expect(shots==9&&shown==3&&(!integrate||(complete==9&&taps==18)),"Trailing output lost");
    }
    // The edge is inside the interval, but closer than the tap guard.
    constexpr double last=.01-1.5e-9;
    seq.markers={{last,"cut",true,true}};
    ExposureGrid edge({90,0,0,1,0,false,.01},seq);
    CaptureFrame frame;frame.timing.physicsTick=0;frame.timing.animationSeconds=0.;
    expect(edge.next().present&&edge.sample(frame).empty(),"Unexpected starting exposure");
    auto shot=edge.next();frame.timeSeconds=shot.at;
    auto outputs=edge.sample(frame);
    expect(shot.at==last&&outputs.size()==1&&outputs[0].complete&&
           outputs[0].weight==1&&!edge.more(),"Cut at the exclusive end crossed its anchor");
}

void testTransport(){
    using namespace std::chrono_literals;
    using Stamp=PresentationId;
    expect(Stamp::epoch(Stamp::pack(1,0))==1&&Stamp::pack(Stamp::lastEpoch,Stamp::frameMask)==UINT64_MAX,
           "Presentation id boundaries");
    rejected([]{Stamp::pack(0,0);});
    rejected([]{Stamp::pack(1,Stamp::frameMask+1);});
    rejected([]{Stamp::pack(Stamp::lastEpoch+1,0);});
    const auto limit=StepWindow::sample(.0125,120,11'111'111);
    expect(limit.tick==1&&limit.through==2&&near(limit.phase(1),.5)&&limit.phase(0)<1.,
           "A prediction extended the sample instead of the producer window");
    rejected([&]{limit.phase(2);});
    rejected([]{StepWindow::sample(0,120,-1);});
    rejected([]{StepWindow::sample(-.001,120);});
    rejected([]{StepWindow::sample(.5,0);});
    rejected([]{StepWindow::sample(std::numeric_limits<double>::quiet_NaN(),120);});
    rejected([]{timeTick(1.e30,120);});
    const auto begin=Clock::time_point{};
    Sequence seq;
    Options o;
    o.headless=o.pipelineSimulation=true;
    o.frames=4;o.fps=90;o.rate=120;o.seek=.25;
    PlaybackClock clock(PlaybackPlan::resolve(o),{},seq,begin);
    rejected([&]{clock.submitted();});
    rejected([&]{clock.forecast();});
    for(uint64_t i=0;i<4;++i){
        auto point=clock.admit(begin,false,2,{});
        expect(point.time.at==.25+double(i)/90&&point.display==i&&point.frame==i&&point.present&&
               point.final==(i==3)&&point.displaySeconds==double(i)/90,"Indexed transport or ordinal drift");
        rejected([&]{clock.admit(begin,false,2,{});});
        rejected([&]{clock.restart(begin);});
        rejected([&]{clock.suspend(begin);});
        auto next=clock.forecast();
        expect(i==3?!next:next==StepWindow::sample(.25+double(i+1)/90,120),"Unreliable forecast");
        expect(!clock.forecast()&&clock.frame()==i&&!clock.waitNs(begin),"Speculative advance was observable");
        clock.submitted();
    }
    expect(!clock.more(),"Advanced beyond take");
    rejected([&]{clock.admit(begin,false,2,{});});
    o.loop=true;
    PlaybackClock loop(PlaybackPlan::resolve(o),{},seq,begin);
    loop.admit(begin,false,.26,{});
    expect(!loop.forecast(),"Crossed a loop boundary");
    loop.submitted();
    auto wrapped=loop.admit(begin,false,.26,{});
    expect(wrapped.wrapped&&near(wrapped.time.at,.25+1./90-.26)&&wrapped.time.tick==0,"Lost subframe cut");
    loop.submitted();
    loop.restart(begin+10ms);
    auto stopped=loop.admit(begin+20ms,true,.26,{});
    expect(stopped.time.at==0&&stopped.frame==2&&stopped.display==2&&!loop.forecast(),
           "Restart reset the sample identity or advanced a paused clock");
    loop.submitted();
    expect(near(loop.admit(begin+1s,false,.26,{}).time.at,1./90),"Restart failed to reset the clock origin");
    loop.submitted();

    PlaybackClock split(PlaybackPlan::resolve(o),{},seq,begin);
    auto first=split.admit(begin,false,.26,{});
    rejected([&]{split.split(first);});
    split.submitted();
    auto cut=split.admit(begin,false,.26,{});
    expect(cut.finishCycle,"Closing interval absent");
    rejected([&]{split.split(first);});
    split.split(cut);
    expect(!cut.present&&!cut.final&&!cut.wrapped&&cut.finishCycle&&cut.time==StepWindow::sample(.26,120)&&
           !split.forecast(),"Terminal sample escaped into presentation or forecast");
    rejected([&]{split.split(cut);});
    split.submitted();
    auto continued=split.admit(begin,false,.26,{});
    expect(continued.frame==2&&continued.display==1&&continued.wrapped&&!continued.finishCycle&&
           continued.time==wrapped.time&&continued.displaySeconds==wrapped.displaySeconds&&
           split.forecast()==StepWindow::sample(wrapped.time.at+1./90,120),"Terminal sample stole next clock");
    split.submitted();
    PlaybackClock replaced(PlaybackPlan::resolve(o),{},seq,begin);
    replaced.admit(begin,false,.26,{});replaced.submitted();
    cut=replaced.admit(begin,false,.26,{});replaced.split(cut);replaced.submitted();
    replaced.restart(begin);
    expect(!replaced.admit(begin,false,.26,{}).wrapped,"Carried a previous wrap through restart");
    replaced.submitted();
    o.loop=false;
    for(auto* blocked:{&o.xr,&o.watch,&o.paused}){
        *blocked=true;
        PlaybackClock blockedClock(PlaybackPlan::resolve(o),{},seq,begin);
        blockedClock.admit(begin,o.paused,2,{});
        expect(!blockedClock.forecast(),"Speculatively used mutable input");
        *blocked=false;
    }
    o.headless=false;
    PlaybackClock wall(PlaybackPlan::resolve(o),{},seq,begin);
    expect(wall.admit(begin+1s,false,2,{}).time.at==.25&&!wall.forecast(),"Advanced on live startup");
    wall.submitted();
    wall.suspend(begin+5s);
    const auto resume=wall.admit(begin+5010ms,false,2,{});
    expect(near(resume.time.at,.26)&&near(resume.displaySeconds,5.01),"Caught up suspended transport");
    wall.submitted();
    expect(near(wall.admit(begin+8s,false,2,{}).time.at,.36),"Stall clamp failed");
    wall.submitted();
    rejected([&]{wall.admit(begin,false,2,{});});
    rejected([&]{wall.admit(begin+8s,false,2,{1234,234});});

    o.seek=0;o.headless=true;o.simulation=wire::SimulationMode::Realtime;
    PlaybackClock paced(PlaybackPlan::resolve(o),{},seq,begin);
    paced.admit(begin,false,2,{});paced.submitted();
    expect(paced.waitNs(begin)>=11'111'111&&paced.waitNs(begin)<11'111'300&&!paced.waitNs(begin+40ms),
           "Incorrect display deadline");
    paced.admit(begin+40ms,false,2,{});paced.submitted();
    expect(paced.waitNs(begin+40ms)<11'111'300&&paced.waitNs(begin+40ms)>=11'111'111,
           "Overdue frame caused unbounded catchup");

    o.loop=true;
    PlaybackClock deferred(PlaybackPlan::resolve(o),{},seq,begin);
    deferred.admit(begin,false,.015,{});deferred.submitted();
    cut=deferred.admit(begin+20ms,false,.015,{});
    deferred.split(cut);deferred.submitted();
    expect(!deferred.waitNs(begin+20ms),"Delayed the pending display by another full period");
    continued=deferred.admit(begin+23ms,false,.015,{});
    expect(continued.wrapped&&!continued.finishCycle&&near(continued.time.at,.005)&&
           deferred.waitNs(begin+23ms)<9'000'000,"Paced double advance");
    deferred.submitted();
    // Closing on a surface uses the current acquired image. The next
    // presentation consumes its own elapsed time, including the overshoot.
    for(bool xr:{false,true}){
        o.xr=xr;o.headless=xr;o.seek=.245;
        PlaybackClock surface(PlaybackPlan::resolve(o),{},seq,begin);
        auto prediction=[&](int64_t i){
            return xr?PlaybackClock::Prediction{1'000'000'000+20'000'000*i,20'000'000}:
                      PlaybackClock::Prediction{};
        };
        surface.admit(begin,false,.26,prediction(0));surface.submitted();
        cut=surface.admit(begin+20ms,false,.26,prediction(1));
        surface.split(cut);
        expect(cut.present&&!cut.wrapped&&cut.display==1&&cut.time==StepWindow::sample(.26,120)&&
               cut.predictedNs==prediction(1).atNs&&!surface.forecast(),"Discarded surface or prediction");
        surface.submitted();
        continued=surface.admit(begin+40ms,false,.26,prediction(2));
        expect(continued.display==2&&continued.frame==2&&continued.wrapped&&!continued.finishCycle&&
               near(continued.time.at,.025)&&continued.predictedNs==prediction(2).atNs,
               "Repeated the previous display or lost boundary overshoot");
        surface.submitted();
    }
    o.loop=false;o.seek=0;
    o.xr=true;
    PlaybackClock headset(PlaybackPlan::resolve(o),{},seq,begin);
    constexpr int64_t base=8'000'000'000'000'000'000LL,period=11'111'111;
    headset.admit(begin,false,2,{base,period});
    expect(!headset.forecast(),"Predicted input was treated as deterministic");
    headset.submitted();
    headset.suspend(begin+80ms);
    const auto viewed=headset.admit(begin+1s,false,2,{base+3*period,period});
    Measure m;
    rejected([&]{viewed.stamp(m);});
    m.frame=1;
    viewed.stamp(m);
    expect(std::abs(m.sampleSeconds-3.*period*1.e-9)<1.e-14&&m.displaySeconds==1&&m.presentation==1&&
           m.predictedNs==base+3*period&&viewed.time.tick==4&&viewed.time.through==5,
           "Truncated XR prediction or sampled on host time");
    headset.submitted();
    rejected([&]{headset.admit(begin+2s,false,2,{base,period});});
    headset.restart(begin+3s);
    expect(headset.admit(begin+3s,false,2,{period,period}).time.at==0,"XR restart kept a stale prediction");
}

void testShutter(){
    Sequence seq;seq.duration=2;
    seq.map={{0,1},{1,0},{2,1}};
    seq.shutter={-.02,.02,{{-.015,.25},{-.005,.25},{.005,.25},{.015,.25}}};
    seq.markers={{.011,"a",false,true},{.011,"b",false,true},{.5,"edit",true,true},
                 {.498,"last",false,true},{1.1,"past",false,true}};
    std::ranges::sort(seq.markers,{},&Marker::at);
    auto check=[&](ExposureClock clock,uint64_t photos,uint32_t overlap){
        ExposureGrid plan(clock,seq);
        PlaybackClock transport({DisplaySource::Indexed,clock.displayHz,120,clock.start,clock.frames,false,false,true},
            {ExposurePlan::Mode::Integrate,clock.photoHz,clock.every,clock.take},seq,{});
        std::optional<StepWindow> forecast;
        uint64_t images=0,frames=0,display=0,anchors=0;
        double last=-1;
        while(plan.more()){
            auto sample=plan.next();
            const auto point=transport.admit({},false,seq.duration,{});
            expect(point.display==sample.index&&point.time.at==sample.at&&point.present==sample.present&&
                   point.capture==sample.capture&&point.frame==frames&&
                   point.final==(sample.present&&sample.index+1==clock.frames)&&(!frames||forecast==point.time),
                   "Shutter forecast drift or offscreen display");
            if(!frames){
                rejected([&]{transport.forecast();});
                rejected([&]{transport.submitted();});
                CaptureFrame wrong;wrong.id=1;
                rejected([&]{transport.exposure(wrong);});
            }
            expect(sample.at>last&&sample.at>=0,"Non-monotonic exposure clock");
            last=sample.at;
            expect(sample.index==display,"Display counter");
            display+=sample.present;anchors+=sample.capture;
            CaptureFrame frame;frame.id=frames++;frame.version=frame.id+500;
            frame.timeSeconds=sample.at;
            frame.timing.animationSeconds=seq.animation(sample.at);
            frame.timing.physicsTick=timeTick(sample.at,120);
            auto expected=plan.sample(frame);
            auto actual=transport.exposure(frame);
            expect(expected.size()==actual.size(),"Changed number of shutter operations");
            for(size_t i=0;i<actual.size();++i){
                auto& a=actual[i];
                auto& b=expected[i];
                expect(a.slot==b.slot&&a.weight==b.weight&&a.first==b.first&&a.anchor==b.anchor&&
                       bool(a.complete)==bool(b.complete),"Lost shutter work during lookahead");
            }
            forecast=transport.forecast();
            transport.submitted();
            expect(transport.more()==plan.more()&&bool(forecast)==plan.more(),"Truncated a post-roll sample");
            for(auto& op:actual)if(op.complete){
                auto& photo=*op.complete;
                auto& info=photo.shutter.value();
                expect(info.exposureIndex==images++,"Exposure order");
                expect(photo.version==photo.id+500&&photo.id<=frame.id,"Anchor identity");
                double sum=0,t=-1;
                for(auto& tap:info.taps){
                    expect(tap.seconds>t&&tap.tick==timeTick(tap.seconds,120),"Tap time or tick");
                    expect(near(tap.animationSeconds,seq.animation(tap.seconds)),"Tap animation");
                    expect((tap.seconds<.5)==(photo.timeSeconds<.5),"Shutter crossed edit");
                    expect(tap.version==tap.frame+500,"Tap snapshot identity");
                    t=tap.seconds;sum+=tap.weight;
                }
                expect(near(sum,1.),"Lost shutter energy");
                if(near(photo.timeSeconds,0)&&seq.shutter.taps.size()==4)expect(info.taps.size()==3&&near(info.taps[0].weight,.5),"Pre-roll");
            }
        }
        expect(images==photos&&images==anchors&&display==clock.frames,"Lost photograph or display");
        expect(plan.issued()==images&&transport.issued()==images&&transport.peakSlots()==plan.peakSlots()&&plan.peakSlots()>=overlap,"Overlap handling");
        if(clock.take&&clock.every==0)expect(last>clock.start+(clock.frames-1)/clock.displayHz,"Missing post-roll");
    };
    check({90,0,24,91,0,true},27,2);
    check({60,.49,0,2,0,true},3,2);
    check({60,0,0,61,20,true},7,2);
    // These two nearby markers straddle a cut, so their clamped windows do not overlap.
    check({30,0,0,31,0,false},3,1);
    seq.shutter={-.02,-.005,{{-.01,1}}};
    check({30,0,0,31,0,false},3,1);
    seq.shutter={.001,.1,{{.03,.2},{.08,.8}}};
    check({90,0,24,91,0,true},27,2);
}
void testGrid(){
    // 94 display samples over [0, 93/90]. Exact exposures at 24 Hz include 7
    // coincident samples. Markers can add exposures, but never duplicates.
    SampleGrid grid{90,24,1.25};
    std::vector<Marker> cues{
        {.72,"before",false,true},{1.25,"first",false,true},
        {1.263,"free",false,true},{1.263,"same",false,true},{1.271,"edit"},
        {1.25+3./90,"on display",false,true},{1.25+1./24,"on sensor",false,true}};
    grid.markers=cues;
    Sequence seq;seq.markers=cues;
    PlaybackClock transport({DisplaySource::Indexed,90,120,1.25,94,false,false,true},
        {ExposurePlan::Mode::Events,24,0,true},seq,{});
    rejected([&]{transport.admit({},true,4,{});});
    rejected([&]{transport.restart({});});
    std::optional<StepWindow> forecast;
    int n=0,exposures=0,visible=0,display=0;
    double previous=-1;
    while(display<94){
        auto a=grid.next();
        auto b=transport.admit({},false,4,{});
        expect(a.at==b.time.at&&a.present==b.present&&a.capture==b.capture&&a.index==b.display&&
               (!n||forecast==b.time),"A cue or presentation was reordered");
        forecast=transport.forecast();
        transport.submitted();
        expect(transport.more()==bool(forecast),"Grid forecast after take");
        expect(a.index==display&&a.at>previous&&a.at>=1.25,"Grid order, duplicate or seek");
        previous=a.at;
        if(a.present)expect(near(a.at,1.25+double(display++)/90),"Off display grid");
        visible+=a.capture&&a.present;
        exposures+=a.capture;
        ++n;
    }
    expect(n==113&&exposures==27&&visible==8&&grid.shot==25,"Independent sampling");
    SampleGrid fast{23.976,240,0};
    for(int i=0;i<24001;++i){
        auto f=fast.next();
        expect(f.capture||f.present,"Empty sample");
        if(f.capture)expect(near(f.at*240,fast.shot-1),"Drift at high exposure frequency");
    }
    for(double hz:{23.976,24.,30.,59.94,60.,90.,120.,240.}){
        DisplayClock playback;
        constexpr double duration=8.4;
        int cuts=0;
        for(int i=1;i<=64000;++i){
            double t=playback.advance(hz);
            cuts+=playback.wrap(t,duration);
            const auto at=double(i)/hz;
            expect(cuts==int(std::floor((at+1.e-9)/duration)),"Repeating an extra final frame");
            expect(std::abs(t-(at-cuts*duration))<1.e-9,"Subframe overshoot lost on loop");
            expect(t>=0&&t<duration,"Loop outside duration");
        }
        double late=3*duration+.003;
        expect(playback.wrap(late,duration)&&near(late,.003),"Long transport overshoot");
        double before=duration-.000001;
        expect(!playback.wrap(before,duration),"Premature cut");
    }
    expect(timeTick(2.8999999999999995,120)==348&&timeTick(2.899999,120)==347,"Physical clock boundary");
}
void testLeases(){
    Sequence seq;
    auto& ch=seq.controls.right;
    ch.leases={{0,.5,Owner::Replay},{.5,1,Owner::Unavailable},{1,2,Owner::Replay}};
    ch.linear=true;
    HandIntent a,b;
    a.source=b.source=Owner::Replay;
    a.hand=b.hand=true;
    a.grip=true;b.timestamp=1.;b.position.x=1;
    ch.replay={{a,0.},{b,1.}};
    devices::Target live;live.grip=true;
    Inputs inputs;inputs.controller.hand=true;inputs.controller.grip=true;
    auto pick=[&](double at){return seq.controls.resolve(at,inputs,live);};
    expect(pick(.48).position.x==0,"Interpolated across controller gap");
    expect(pick(.5).source==Owner::Unavailable&&!pick(.5).hand&&!pick(.5).grip,
           "Replaced unavailable input with a held live button");
    expect(!pick(1).grip&&pick(1).position.x==1,"Wrong pose at second lease");
    ch.leases={{0,2,Owner::Replay}};
    expect(pick(.25).position.x==.25f&&pick(.25).grip,"Linear stroke or discrete button");
    // A device observation may precede or follow the simulation time at
    // which the recorded action took effect. Only the latter orders replay.
    ch.replay[0].timestamp=.280;
    ch.replay[1].timestamp=.145;
    expect(pick(.25).position.x==.25f&&near(pick(.25).timestamp,.280)&&
           near(pick(1).timestamp,.145),"Rescheduled control by source timestamp");
    ch.replay[1].cancelled=true;
    expect(pick(.25).position.x==0&&!pick(.25).cancelled&&pick(1).cancelled,"Predicted tracking cancellation");
}
void testEvents(const char* name){
    Program program=Program::read(name);
    auto seq=Sequence::read(program);
    devices::Target s;
    Inputs inputs;
    auto pick=[&](double t){return seq.controls.resolve(t,inputs,s);};
    expect(pick(1.85).source==Owner::Replay&&pick(2.89999999).source==Owner::Replay,"Lease entry");
    expect(pick(2.8999999999999995).source==Owner::Timeline,"Lease exit");
    expect(near(pick(2.089).timestamp,1.98)&&near(pick(2.09).timestamp,2.09),"Read future replay input");
    Signals signals;
    bool cut=false,capture=false;
    seq.markers[0].capture=true;
    signals.cross(seq,inputs,2.900001,3,120,cut,capture,1.2);
    expect(!capture&&signals.count==7,"Seek triggered an earlier exposure or lost events");
    auto& a=signals.items;
    expect(a[2].type==EventType::Ownership&&a[3].type==EventType::Marker&&a[3].owner==Owner::Replay
        &&a[3].tick==222&&a[4].tick==266&&a[5].owner==Owner::Timeline&&a[6].tick==348,"Cue timing");
    signals.cross(seq,inputs,3.,3,120,cut,capture,1.2);
    expect(signals.count==7,"Duplicate event");
    PhysicsState p;p.contacts.valid=true;p.grabbed=true;p.justGrabbed=true;p.grabbedId=42;
    signals.observe(p,3,360,3,Owner::Timeline,true);
    p.justReleased=true;p.justGrabbed=false;p.grabbed=false;p.grabbedId=noBody;
    signals.observe(p,3,361,3.+1./120,Owner::Timeline,true);
    expect(a[7].value==42&&a[8].type==EventType::Release&&a[8].value==42,"Lost release id");
    seq.map={{0,0},{1,2},{2,2},{4,1}};
    expect(near(seq.animation(.5),1)&&near(seq.animation(1.5),2)&&near(seq.animation(3),1.5),"Freeze or reverse");
    signals.reset();
    for(int k=0;k<523;k++)signals.push({});
    expect(signals.count==512&&signals.missed==11,"Event buffer bound");
    signals.reset();expect(signals.count==0&&signals.missed==11,"Cumulative dropped events");
}
}
int main(int argc,char** argv){
    try{
        expect(argc==2,"Expected relay program");
        testInterval();testTransport();testGrid();testShutter();testLeases();testCoalescedInput();testEvents(argv[1]);testAnimationMaps(argv[1]);
        std::cout<<"Clocks, input arbitration, authored captures and event continuity passed\n";
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
