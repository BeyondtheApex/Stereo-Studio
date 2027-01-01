#pragma once
#include "Exposure.hpp"
#include "Launch.hpp"
#include "TimeDomain.hpp"

namespace studio {

enum class DisplaySource { Indexed,Wall,Predicted };

struct PlaybackPlan {
    DisplaySource source{};
    double fps{},rate{},seek{};
    uint64_t frames{};
    bool loop{},paced{},forecast{},surface{};
    double end{};
    static PlaybackPlan resolve(const Options& o){
        const bool paced=o.headless&&!o.xr&&o.realtimeClock();
        const auto source=o.xr?DisplaySource::Predicted:
            o.headless&&!paced?DisplaySource::Indexed:DisplaySource::Wall;
        return {source,o.fps,o.rate,o.seek,o.frames,o.loop,paced,
            o.pipelineSimulation&&source==DisplaySource::Indexed&&!o.watch,!o.headless||o.xr,o.endSeconds};
    }
};

struct PlaybackSample {
    StepWindow time;
    uint64_t frame{},display{};
    double displaySeconds{};
    int64_t predictedNs{};
    bool present{},capture{},final{},wrapped{},finishCycle{};

    OutputSet outputs{};
    void stamp(Measure& m)const{
        ensure(m.frame==frame,"Measure and admitted sample differ");
        m.displaySeconds=displaySeconds;
        m.presented=present;
        m.presentation=display;
        m.predictedNs=predictedNs;
        m.sampleSeconds=time.at;
    }
};

// The owner admits one sample after it has a destination. A shutter, an
// optional fixed-step forecast and all views share that one admission.
// The only lookahead state is the next *offline* point of the same epoch.
class PlaybackClock {
public:
    using Time=Clock::time_point;
    struct Prediction {int64_t atNs{},periodNs{};};
private:
    const PlaybackPlan plan;
    const bool merged;
    const Time started;
    Time last,deadline;
    Clock::duration period{};
    uint64_t frames{},displays{};
    int64_t predicted{};
    double at{};
    DisplayClock indexed;
    SampleGrid grid;
    std::optional<ExposureTimeline> shutter;
    std::optional<OfflineSample> queued;
    bool initial=true,admitted{},bound{},present{},canForecast{},splitAllowed{},resumeWrap{};
    double duration{};

    bool moreAfter(uint64_t display)const{
        if(shutter)return shutter->more();
        if(!plan.frames||display<plan.frames)return true;
        // A faster camera or an authored cue may outlive the final
        // display ordinal while still inside the requested interval.
        if(!merged||!plan.end)return false;
        auto probe=grid;
        return probe.next().at+1.e-9<plan.end;
    }
    OfflineSample nextPoint(){return shutter?shutter->next():grid.next();}
public:
    PlaybackClock(PlaybackPlan config,ExposurePlan photo,const Sequence& sequence,Time begin)
        :plan(config),merged(photo.mode!=ExposurePlan::Mode::Display),started(begin),last(begin),
         deadline(begin),at(plan.seek),indexed{at},grid{plan.fps,photo.take?photo.rate:0.,at}{
        ensure(std::isfinite(plan.fps)&&plan.fps>0&&std::isfinite(plan.rate)&&plan.rate>0&&
               std::isfinite(plan.seek)&&plan.seek>=0,
               "Invalid playback settings");
        ensure(!merged||(plan.source==DisplaySource::Indexed&&plan.frames&&!plan.loop),
               "Exact exposure grid requires an uninterrupted take");
        ensure(!plan.forecast||plan.source==DisplaySource::Indexed,"Mutable clock cannot forecast");
        if(plan.paced)period=std::chrono::ceil<Clock::duration>(std::chrono::duration<double>(1./plan.fps));
        ensure(photo.rates.size()<=OutputSet{}.size(),"Too many output clocks");
        if(merged)grid.markers=sequence.markers;
        if(photo.mode==ExposurePlan::Mode::Integrate)
            shutter.emplace(ExposureClock{plan.fps,at,photo.rate,plan.frames,photo.every,photo.take,plan.end},sequence,photo.rates,photo.triggers);
        else if(merged&&!photo.rates.empty()){
            ensure(photo.triggers.empty()||photo.triggers.size()==photo.rates.size(),"Inconsistent event clocks");
            for(size_t i=0;i<photo.triggers.size();++i)
                if(photo.triggers[i].named)grid.named.set(i);
            if(grid.named.count()==photo.rates.size())grid.markers={};
            auto selected=[&](size_t i){return (photo.take||grid.named.test(i))?photo.rates[i]:0.;};
            grid.shutterHz=selected(0);
            for(size_t i=1;i<photo.rates.size();++i)grid.additional.push_back({selected(i)});
        }
    }
    PlaybackClock(const PlaybackClock&)=delete;
    PlaybackClock& operator=(const PlaybackClock&)=delete;
    const char* source()const noexcept{
        return plan.source==DisplaySource::Predicted?"xr":plan.source==DisplaySource::Indexed?"samples":"wall";
    }
    uint64_t frame()const noexcept{return frames;}
    uint64_t display()const noexcept{return displays;}
    bool more()const{return queued||moreAfter(displays);}
    uint64_t issued()const noexcept{return shutter?shutter->issued():0;}
    uint32_t peakSlots()const noexcept{return shutter?shutter->peakSlots():0;}
    uint64_t waitNs(Time now)const noexcept{
        if(!plan.paced||resumeWrap||now>=deadline)return 0;
        return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(deadline-now).count());
    }
    void suspend(Time now){
        ensure(!admitted,"Cannot suspend an admitted sample");
        last=now;
    }
    void restart(Time now){
        ensure(!admitted&&!merged,"Cannot restart an in-flight or exact exposure");
        indexed={};
        at=0;
        last=now;
        initial=true;
        resumeWrap=false;
        predicted=0;
    }
    PlaybackSample admit(Time now,bool paused,double length,Prediction xr){
        ensure(!admitted&&more(),"Out-of-order sample admission");
        ensure(!merged||!paused,"Cannot pause an exact exposure grid");
        ensure(now>=last,"Regressing display clock");
        auto elapsed=millis(last,now)*.001;
        if(plan.source==DisplaySource::Predicted){
            ensure(xr.periodNs>=0&&(!predicted||xr.atNs>=predicted),"Invalid display prediction");
            elapsed=predicted?double(uint64_t(xr.atNs)-uint64_t(predicted))*1.e-9:0.;
            predicted=xr.atNs;
        }else ensure(!xr.atNs&&!xr.periodNs,"Unexpected display prediction");
        const bool resume=std::exchange(resumeWrap,false);
        if(plan.paced&&!resume)deadline=(deadline+period<=now?now:deadline)+period;
        bool capture=false;
        OutputSet outputs;
        present=true;
        if(merged){
            const auto point=queued?*queued:nextPoint();
            queued.reset();
            ensure(point.index==displays,"Exposure ordinal diverged");
            present=point.present;
            capture=point.capture;
            outputs=point.outputs;
            at=point.at;
        }else if(!initial&&!paused&&(!resume||plan.surface)){
            at=plan.source==DisplaySource::Indexed?indexed.advance(plan.fps):at+std::clamp(elapsed,0.,.1);
        }
        last=now;
        duration=length;
        const bool wrapped=(plan.loop&&indexed.wrap(at,duration))||resume;
        splitAllowed=wrapped&&!initial&&!resume;
        initial=false;
        const bool final=present&&(plan.frames?displays+1==plan.frames:displays==0);
        const double wall=plan.source==DisplaySource::Indexed?double(displays)/plan.fps:millis(started,now)*.001;
        admitted=true;
        bound=!shutter;
        canForecast=plan.forecast&&!paused;
        return {StepWindow::sample(at,plan.rate,xr.periodNs),frames,displays,wall,predicted,
                present,capture,final,wrapped,splitAllowed,outputs};
    }
    // An acquired surface must consume exactly its current prediction.
    // The closing state can use that display. An unbound take instead adds
    // an offscreen sample and keeps the next display ordinal and overshoot.
    void split(PlaybackSample& sample){
        ensure(admitted&&bound&&splitAllowed&&sample.finishCycle&&sample.frame==frames&&
               sample.wrapped&&sample.present,"Invalid terminal sample");
        sample.time=StepWindow::sample(duration,plan.rate);
        if(!plan.surface)present=sample.present=sample.final=false;
        sample.wrapped=splitAllowed=canForecast=false;
        resumeWrap=true;
    }
    std::vector<ExposureOp> exposure(const CaptureFrame& metadata){
        ensure(admitted&&shutter&&!bound&&metadata.id==frames&&metadata.timeSeconds==at,
               "Exposure does not match admission");
        auto ops=shutter->sample(metadata);
        bound=true;
        return ops;
    }
    std::optional<StepWindow> forecast(){
        ensure(admitted&&bound,"Forecast before sampling");
        if(!std::exchange(canForecast,false))return {};
        const auto after=displays+present;
        if(!moreAfter(after))return {};
        if(merged){
            queued=nextPoint();
            return StepWindow::sample(queued->at,plan.rate);
        }
        auto copy=indexed;
        auto future=copy.advance(plan.fps);
        if(plan.loop&&copy.wrap(future,duration))return {};
        return StepWindow::sample(future,plan.rate);
    }
    void submitted(){
        ensure(admitted&&bound,"Submission without a complete sample");
        ++frames;
        displays+=present;
        admitted=false;
    }
};
} // namespace studio
