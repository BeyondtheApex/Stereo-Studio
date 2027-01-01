#include "Exposure.hpp"
#include <algorithm>
#include <functional>

namespace studio {
namespace {
constexpr double never=std::numeric_limits<double>::infinity();
constexpr double eps=1.e-9;
}
ExposureGrid::ExposureGrid(ExposureClock c,const Sequence& seq)
    :clock(c),shutter(seq.shutter),markers(seq.markers){
    ensure(!shutter.taps.empty()&&clock.displayHz>0&&clock.frames>0,"Invalid shutter grid");
    if(clock.trigger.named){
        const auto frames=clock.trigger.frames;
        ensure(frames.empty()?(std::isfinite(clock.photoHz)&&clock.photoHz>0):
            (!clock.photoHz&&frames.back()<clock.frames&&
             std::ranges::adjacent_find(frames,std::greater_equal<>{})==frames.end()),
            "Invalid named exposure trigger");
    }
    last=clock.start+double(clock.frames-1)/clock.displayHz;
    stop=clock.end>0?std::max(clock.start,clock.end-2*eps):std::max(last,seq.duration);
    for(auto& m:markers)if(m.cut)cuts.push_back(m.at);
    if(clock.trigger.named)markers={}; // Cuts still clamp taps on all tracks.
    schedule();
}
void ExposureGrid::schedule(){
    double regular=never;
    if(clock.trigger.named){
        const auto frames=clock.trigger.frames;
        if(frames.empty())regular=clock.start+double(periodic)/clock.photoHz;
        else if(periodic<frames.size())regular=clock.start+double(frames[periodic])/clock.displayHz;
    }else if(clock.take){
        if(clock.every){
            const auto index=periodic*clock.every;
            if(index<clock.frames)regular=clock.start+double(index)/clock.displayHz;
        }else if(clock.photoHz>0)regular=clock.start+double(periodic)/clock.photoHz;
        else if(!periodic)regular=last;
    }
    while(cue<markers.size()&&(!markers[cue].capture||markers[cue].at+eps<clock.start))++cue;
    double marker=cue<markers.size()?markers[cue].at:never;
    double at=std::max(clock.start,std::min(marker,regular));
    if(clock.end>0?at+eps>=clock.end:at>last+eps){pending.reset();return;}
    if(regular<=at+eps)++periodic;
    while(cue<markers.size()&&markers[cue].at<=at+eps)++cue;
    auto& w=pending.emplace();
    w.at=at;
    // An admitted cut can be closer to the end than the tap guard.
    // Keep its own anchor in the clamp interval, even at sub-frame cuts.
    w.hi=std::max(at,stop);
    auto cut=std::ranges::upper_bound(cuts,at+eps);
    if(cut!=cuts.begin())w.lo=std::min(at,cut[-1]);
    if(clock.end>0)w.lo=std::max(w.lo,clock.start);
    // Animation curves use float seconds. Retreat by a full float ULP so
    // a stepped camera track cannot evaluate on the other side of an edit.
    if(cut!=cuts.end())w.hi=std::min(w.hi,std::max(at,std::min(*cut-2*eps,
        double(std::nextafter(float(*cut),-std::numeric_limits<float>::infinity())))));
}
double ExposureGrid::nextTime(const Window& w)const{
    double time=w.anchored?never:w.at;
    if(w.tap<shutter.taps.size())time=std::min(time,
        std::clamp(w.at+shutter.taps[w.tap].offset,w.lo,w.hi));
    return time;
}
bool ExposureGrid::more()const{return display<clock.frames||pending||!active.empty();}
OfflineSample ExposureGrid::next(){
    ensure(due.empty()&&more(),"Exposure grid consumed out of order");
    const double presentation=display<clock.frames?clock.start+double(display)/clock.displayHz:never;
    double at=presentation;
    for(auto& w:active)at=std::min(at,nextTime(w));
    if(pending)at=std::min(at,nextTime(*pending));
    while(pending&&nextTime(*pending)<=at+eps){
        auto& w=active.emplace_back(std::move(*pending));
        w.index=counter++;
        if(vacant.empty())w.slot=slots++;
        else{w.slot=vacant.back();vacant.pop_back();}
        schedule();
    }
    const bool show=presentation<=at+eps;
    if(show)at=presentation;
    bool anchor=false;
    for(auto& w:active){
        if(nextTime(w)>at+eps)continue;
        Due op{&w};
        op.first=w.tap==0;
        op.anchor=!w.anchored&&w.at<=at+eps;
        anchor|=op.anchor;w.anchored|=op.anchor;
        while(w.tap<shutter.taps.size()){
            const auto& tap=shutter.taps[w.tap];
            if(std::clamp(w.at+tap.offset,w.lo,w.hi)>at+eps)break;
            op.weight+=tap.weight;++w.tap;
        }
        op.finish=w.anchored&&w.tap==shutter.taps.size();
        due.push_back(op);
    }
    auto ordinal=display;if(show)++display;
    return {ordinal,at,show,anchor};
}
std::vector<ExposureOp> ExposureGrid::sample(const CaptureFrame& metadata){
    std::vector<ExposureOp> ops;
    ops.reserve(due.size());
    size_t completed=0;
    for(auto& entry:due){
        auto& w=*entry.window;
        auto& f=w.record;
        if(entry.anchor){
            auto pendingTaps=std::move(f.shutter);
            f=metadata;f.shutter=std::move(pendingTaps);
        }
        if(!f.shutter){
            f.shutter.emplace(CaptureShutter{w.index,shutter.open,shutter.close});
            f.shutter->taps.reserve(shutter.taps.size());
        }
        if(entry.weight>0){
            f.shutter->taps.push_back({metadata.id,metadata.version,metadata.timing.physicsTick.value(),
                metadata.timeSeconds,metadata.timing.animationSeconds.value(),entry.weight});
        }
        auto& op=ops.emplace_back(ExposureOp{w.slot,float(entry.weight),entry.first,entry.anchor});
        if(entry.finish){
            ensure(&active[completed++]==&w,"Non-monotonic shutter completion");
            op.complete=std::make_shared<CaptureFrame>(std::move(f));
            vacant.push_back(w.slot);
        }
    }
    due.clear();
    while(completed){active.pop_front();--completed;}
    return ops;
}
ExposureTimeline::ExposureTimeline(ExposureClock c,const Sequence& seq,std::span<const double> rates,
                                   std::span<const ShutterTrigger> triggers){
    ensure(triggers.empty()||triggers.size()==rates.size(),"Inconsistent trigger and shutter counts");
    ensure(rates.size()<=OutputSet{}.size(),"Too many shutter clocks");
    tracks.reserve(std::max<size_t>(rates.size(),1));
    if(rates.empty())tracks.emplace_back(c,seq);
    for(size_t i=0;i<rates.size();++i){
        c.photoHz=rates[i];
        if(!triggers.empty())c.trigger=triggers[i];
        tracks.emplace_back(c,seq);
    }
}
bool ExposureTimeline::more()const{
    return std::ranges::any_of(tracks,[](const auto& t){return t.next||t.grid.more();});
}
OfflineSample ExposureTimeline::next(){
    ensure(due.none()&&more(),"Expected metadata for the preceding exposure");
    OfflineSample point{UINT64_MAX,never,false,false};
    for(auto& t:tracks){
        if(!t.next&&t.grid.more())t.next=t.grid.next();
        if(t.next)point.at=std::min(point.at,t.next->at);
    }
    const double earliest=point.at;
    for(size_t i=0;i<tracks.size();++i){
        auto& item=tracks[i].next;
        if(!item||item->at>earliest+eps)continue;
        ensure(point.index==UINT64_MAX||point.index==item->index,"Diverging presentation ordinals");
        point.index=item->index;
        if(item->present){point.at=item->at;point.present=true;}
        if(item->capture){point.capture=true;point.outputs.set(i);}
        due.set(i);
        item.reset();
    }
    return point;
}
std::vector<ExposureOp> ExposureTimeline::sample(const CaptureFrame& metadata){
    ensure(due.any(),"Shutter metadata supplied twice");
    std::vector<ExposureOp> result;
    for(uint32_t i=0;i<tracks.size();++i)if(due.test(i)){
        auto ops=tracks[i].grid.sample(metadata);
        for(auto& op:ops)op.stream=i;
        if(result.empty())result=std::move(ops);
        else for(auto& op:ops)result.push_back(std::move(op));
    }
    due.reset();
    return result;
}
uint64_t ExposureTimeline::issued()const{
    uint64_t count=0;
    for(const auto& t:tracks)count+=t.grid.issued();
    return count;
}
uint32_t ExposureTimeline::peakSlots()const{
    uint32_t count=0;
    for(const auto& t:tracks)count+=t.grid.peakSlots();
    return count;
}
} // namespace studio
