#pragma once
#include "runtime/Launch.hpp"
#include "runtime/Exposure.hpp"
#include "SceneRenderer.hpp"
#include <algorithm>
#include <cmath>
#include <utility>

namespace studio {

// One host admission per instant, with independent deadline cursors. A live
// sample can report missed deadlines, but cannot invent a past presentation.
class OutputClock {
    struct Track {
        double origin{},hz{};
        PeriodicClock cadence;
        const wire::LaunchEvent* source{};
        uint64_t requests{},skipped{};
    };
    const Options& options_;
    const Sequence& sequence_;
    std::vector<Track> tracks_;

    bool live(size_t index,const Measure& m,bool recording){
        auto& track=tracks_[index];
        auto& cadence=track.cadence;
        const auto& o=options_;
        const auto requestedHz=rate(index);
        const bool periodic=(track.source||!o.photos.empty())&&requestedHz>0;
        if(merge||!m.presented||o.noCapture||m.presentation<o.photoWarmup||(!recording&&!periodic)){
            cadence.stop();
            return false;
        }
        const double hz=requestedHz>0?requestedHz:24.;
        const double t=m.sampleSeconds;
        if(hz!=cadence.rate()){
            if(!periodic||o.photoWarmup||cadence.rate())track.origin=t;
            cadence.start(track.origin,hz);
        }
        auto due=cadence.take(t);
        if(!due)return false;
        if(m.costs&&!m.costs->cadence)m.costs->cadence=due;
        track.skipped+=due.skipped;
        skipped+=due.skipped;
        maxDelaySeconds=std::max(maxDelaySeconds,due.delay);
        ++periodicRequests;
        return true;
    }

public:
    struct Triggers {
        bool& key;
        bool& action;
        bool recording{};
    };

    bool scheduled{},integrate{},merge{};
    uint64_t skipped{},periodicRequests{},keyPresses{},actions{},requests{};
    double maxDelaySeconds{};

    OutputClock(const Options& o,const Sequence& seq,std::span<const gpu::outputs::Stream> outputs={})
        :options_(o),sequence_(seq){
        rebind(outputs);
        const bool markers=manual()&&std::ranges::any_of(seq.markers,&Marker::capture);
        scheduled=!o.noCapture&&(!o.photos.empty()||markers||o.eventSources);
        integrate=scheduled&&o.exact&&!seq.shutter.taps.empty();
        merge=o.exact&&scheduled&&(integrate||((!o.photos.empty()||o.eventSources)&&periodic())||markers);
    }
    double rate(size_t stream=0)const noexcept{
        if(auto* source=tracks_[stream].source)return source->frequencyHz.value_or(0.);
        if(options_.photoEvery)return 0.;
        if(options_.photoHz>0)return options_.photoHz;
        const auto hz=tracks_[stream].hz;
        return hz>0?hz:sequence_.photoHz;
    }
    size_t count()const noexcept{return tracks_.size();}
    uint64_t requested(size_t stream)const{return tracks_.at(stream).requests;}
    uint64_t missed(size_t stream)const{return tracks_.at(stream).skipped;}
    // A manual trigger reaches only the unqualified and built-in capture streams.
    bool manual()const noexcept{
        return !options_.noCapture&&std::ranges::any_of(tracks_,[](const Track& t){return !t.source;});
    }
    bool periodic()const noexcept{
        for(size_t i=0;i<count();++i)if(rate(i)>0)return true;
        return false;
    }
    ExposurePlan plan()const{
        using Mode=ExposurePlan::Mode;
        ensure(!merge||(!options_.paused&&!options_.watch&&!options_.loop),
               "Exact exposure grid requires an uninterrupted take");
        ExposurePlan result{integrate?Mode::Integrate:merge?Mode::Events:Mode::Display,
                            rate(),options_.photoEvery,!options_.photos.empty()};
        if(merge&&(count()>1||options_.eventSources)){
            for(size_t i=0;i<count();++i){
                const auto* source=tracks_[i].source;
                result.rates.push_back(rate(i));
                if(options_.eventSources){
                    auto& trigger=result.triggers.emplace_back();
                    trigger.named=bool(source);
                    if(source&&source->frames)trigger.frames=*source->frames;
                }
            }
        }
        return result;
    }
    void rebind(std::span<const gpu::outputs::Stream> outputs){
        ensure(outputs.size()<=OutputSet{}.size(),"Too many output endpoints");
        const auto old=tracks_.size();
        tracks_.resize(std::max<size_t>(1,outputs.size()));
        for(size_t i=0;i<count();++i){
            auto& t=tracks_[i];
            if(i>=old)t.origin=options_.seek;
            t.hz=outputs.empty()?0.:outputs[i].frequencyHz;
            const wire::LaunchEvent* bound=nullptr;
            if(!outputs.empty()){
                const auto& name=outputs[i].event;
                if(!name.empty()&&name!=wire::ActionNames[size_t(wire::Action::capture)]){
                    ensure(options_.eventSources,"Unbound scene output event "+name);
                    const auto& sources=options_.eventSources->sources;
                    auto it=std::ranges::find(sources,name,&wire::LaunchEvent::name);
                    ensure(it!=sources.end(),"Unbound scene output event "+name);
                    bound=&*it;
                }
            }
            if(t.source!=bound)t.cadence.stop();
            t.source=bound;
        }
    }
    void seek(double time)noexcept{
        for(auto& track:tracks_){track.origin=time;track.cadence.stop();}
    }

    ReadRequest sample(const Measure& m,const CaptureOutputs& settings,bool final,bool authored,Triggers event,OutputSet due={}){
        const auto& o=options_;
        const auto t=m.sampleSeconds;
        ReadRequest r;
        r.id=m.frame;r.version=m.version;r.seconds=t;r.offscreenSample=!m.presented;
        // Always consume both events. A disabled request must never fire on
        // the next sample, and coincident events share one immutable version.
        const bool key=std::exchange(event.key,false);
        const bool action=std::exchange(event.action,false);
        if(m.costs){
            m.costs->cadence={};
            m.costs->cameraKey=key;m.costs->cameraAction=action;
        }
        keyPresses+=key;actions+=action;

        for(size_t i=0;i<count();++i){
            const auto* source=tracks_[i].source;
            const bool anchor=authored&&(due.none()?!source:due.test(i));
            bool take=!o.noCapture&&!source&&(key||action);
            if(integrate&&(anchor||t+1.e-9<o.seek||m.presentation>=o.frames))take=false;
            if(merge&&!integrate)take|=anchor;
            if(!o.noCapture&&!integrate&&m.presented){
                if(source&&source->frames)take|=std::ranges::binary_search(*source->frames,m.presentation);
                else if(!source&&!o.photos.empty()&&rate(i)==0&&
                        (o.photoEvery?m.presentation%o.photoEvery==0:final))take=true;
            }
            take|=live(i,m,!source&&event.recording);
            // An integrated anchor is a request too. Its taps and the final
            // writer handoff are not extra shutter events.
            if(take||(integrate&&anchor)){
                ++tracks_[i].requests;
                ++requests;
            }
            if(take)r.streams.set(i);
        }
        r.photo=r.streams.any();
        if(r.photo||integrate){
            r.depth=o.depth;r.options=settings;
            r.timing.inputSeconds=m.inputSeconds;
            r.timing.animationSeconds=m.animationSeconds;
            r.timing.physicsTick=m.tick;
            r.timing.simulationSeconds=m.simulationSeconds;
            if(m.presented)r.timing.displaySeconds=m.displaySeconds;
            if(m.predictedNs)r.timing.predictedDisplayNs=m.predictedNs;
            r.timing.sampleSeconds=t;
        }
        return r;
    }
};

} // namespace studio
