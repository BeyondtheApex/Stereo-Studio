#pragma once
#include "devices/Observation.hpp"
#include "devices/Controller.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include <array>
#include <chrono>
#include <fstream>
#include <nlohmann/json.hpp>

namespace studio {
// Observations can arrive during non-rendered XR frames. Keep the last valid
// transform on loss. InputHistory transfers unsolved releases to the next tick.
class ControllerFeed {
    struct Slot{
        ControllerSample latest{};
        HandIntent target{};
        bool releasePending=false,cancelPending=false;
        void push(const ControllerSample& sample){
            if(!sample.sequence||sample.sequence==latest.sequence)return;
            latest=sample;
            releasePending|=sample.released;cancelPending|=sample.cancelled;
            if(sample.tracked){
                target.hand=target.orientation=true;
                target.position=sample.position;target.rotation=sample.orientation;
                target.source=Owner::Controller;
            }else target.source=Owner::Unavailable;
            target.grip=sample.tracked&&sample.grip;
        }
        HandIntent input(double t)const{
            auto value=target;value.timestamp=t;
            if(releasePending)value.grip=false;
            value.cancelled=cancelPending;
            return value;
        }
    } left,right;
public:
    void observe(const ControllerSample& l,const ControllerSample& r){left.push(l);right.push(r);}
    void sample(Inputs& out,double t){
        out.controller=right.input(t);
        out.controllerRelease=right.releasePending;
        out.left=left.input(t);
        right.releasePending=right.cancelPending=false;
        left.releasePending=left.cancelPending=false;
    }
    const ControllerSample& data(bool leftSide)const{return leftSide?left.latest:right.latest;}
};

// Optional cold diagnostic output. If disabled, no JSON, filesystem I/O or
// per-event dynamic allocation is done by the control and feedback path.
class InputLog {
    std::ofstream stream;
    static nlohmann::json pose(const HandIntent& v){
        auto p=v.position;auto q=v.rotation;
        nlohmann::json entry={{"owner",ownerNames[int(v.source)]},{"position",{p.x,p.y,p.z}},
                              {"grip",v.grip},{"weight",v.weight},{"cancelled",v.cancelled},{"timestamp",v.timestamp},{"targeted",v.hand}};
        if(v.origin.source)entry["input"]=v.origin;
        if(v.orientation)entry["rotation"]={q.x,q.y,q.z,q.w};
        return entry;
    }
    static nlohmann::json measured(const ControllerSample& s){
        auto p=s.position;auto q=s.orientation;
        return {{"position",{p.x,p.y,p.z}},{"rotation",{q.x,q.y,q.z,q.w}},
                {"sequence",s.sequence},{"revision",s.revision},{"source",s.source},
                {"poseValid",s.poseValid},{"tracked",s.tracked},{"focus",s.focused},
                {"gripActive",s.gripActive},{"gripValue",s.gripValue},{"grip",s.grip},{"armed",s.armed},
                {"pressed",s.pressed},{"cancelled",s.cancelled},{"released",s.released},{"gripChanged",s.gripChanged},
                {"changeNs",std::to_string(s.gripChangeNs)},{"predictedNs",std::to_string(s.predictedDisplayNs)},
                {"hostSync",s.syncSeconds}};
    }
    uint64_t lastLeft{},lastRight{};
    void write(const nlohmann::json& json){
        stream<<json.dump()<<'\n';
        ensure(stream.good(),"Failed to write input trace");
    }
public:
    explicit InputLog(const fs::path& file){
        if(file.empty())return;
        if(!file.parent_path().empty())fs::create_directories(file.parent_path());
        stream.open(file);ensure(stream.is_open(),"Cannot create input log");
    }
    void observation(const ControllerFeed& feed,uint64_t epoch,bool rendered){
        if(!stream.is_open())return;
        const auto& l=feed.data(true);const auto& r=feed.data(false);
        if(l.sequence==lastLeft&&r.sequence==lastRight)return;
        lastLeft=l.sequence;lastRight=r.sequence;
        write({{"kind","controller"},{"epoch",epoch},{"rendered",rendered},{"left",measured(l)},{"right",measured(r)}});
    }
    bool active()const{return stream.is_open();}
    void admission(uint64_t epoch,double rate,const devices::Poll& observed){
        if(!active())return;
        const auto& in=observed.value;
        ensure(observed.tick<=UINT32_MAX,"Recorded input tick overflow");
        const auto poll=devices::sample(in,uint32_t(observed.tick),observed.cut);
        write({{"kind","observed_input"},{"epoch",epoch},{"rate",rate},{"poll",poll}});
    }
    void fixed(uint64_t epoch,double t,uint64_t tick,const HandIntent& r,bool independent=false){
        nlohmann::json row={{"kind","fixed_input"},{"epoch",epoch},{"transport",t},{"tick",tick},{"right",pose(r)}};
        if(independent)row["independent"]=true;
        write(row);
    }
    struct Selection {
        uint64_t epoch,frame,presentation,tick;
        double transport;
        bool presented;
    };
    struct XrStamp {
        uint64_t leftSequence,rightSequence;
        int64_t predictedNs;
        std::chrono::steady_clock::time_point beginReturn,submitReturn,endReturn;
        int64_t periodNs;
    };
    void selected(Selection s,const HandIntent& l,const HandIntent& r,const XrStamp* xr){
        if(!stream.is_open())return;
        nlohmann::json row={{"kind",s.presented?"input":"sample_input"},{"epoch",s.epoch},
                            {"frame",s.frame},{"presentation",s.presentation},{"transport",s.transport},
                            {"tick",s.tick},{"left",pose(l)},{"right",pose(r)}};
        if(xr){
            // Same monotonic clock as ControllerReading::syncSeconds. XrTime remains
            // in its own domain, encoded as a string for JSON readers with doubles.
            auto host=[](auto stamp){return std::chrono::duration<double>(stamp.time_since_epoch()).count();};
            row["xr"]={{"leftSequence",xr->leftSequence},{"rightSequence",xr->rightSequence},
                       {"predictedNs",std::to_string(xr->predictedNs)},{"periodNs",std::to_string(xr->periodNs)},
                       {"hostBeginReturn",host(xr->beginReturn)},
                       {"hostSubmitReturn",host(xr->submitReturn)},{"hostEndReturn",host(xr->endReturn)}};
        }
        write(row);
    }
};

// Diagnostics keep logical execution separate from presentation. A retiring
// command can be applied without any image and has no input after the cut.
class EventLog {
    std::ofstream stream;
public:
    explicit EventLog(const fs::path& file){
        if(file.empty())return;
        if(!file.parent_path().empty())fs::create_directories(file.parent_path());
        stream.open(file);ensure(stream.is_open(),"Cannot create signal log");
    }
    bool active()const{return stream.is_open();}
    struct Delivery {
        std::optional<uint64_t> frame;
        bool retiring{},presented{};
    };
    void consume(EventBatch& signals,const Sequence& sequence,bool receipts,uint64_t tick,Delivery delivery){
        const auto [frame,retiring,presented]=delivery;
        if(active()){
            for(size_t n=0;n<signals.count;++n){
                const auto& e=signals.items[n];
                nlohmann::json event={{"type",eventNames[int(e.type)]},{"owner",ownerNames[int(e.owner)]},
                    {"tick",e.tick},{"epoch",e.epoch},{"transport",e.at},{"value",e.value}};
                if(frame)event["frame"]=*frame;
                if(retiring)event["presented"]=presented;
                if(receipts){
                    event["serial"]=e.serial;
                    event["commands"]=e.applied;
                    if(e.applied){
                        if(frame)event["sampleTick"]=tick;
                        if(e.firstInputTick&&(!retiring||e.firstInputTick<=tick))
                            event["firstInputTick"]=e.firstInputTick;
                    }
                    event["result"]=wire::BehaviorResultNames[static_cast<size_t>(e.result)];
                }
                if(e.type==EventType::Release)event["cancelled"]=e.cancelled;
                if(e.type==EventType::Ownership)event["hand"]=e.leftHand?"left":"right";
                if(e.type==EventType::Marker)event["name"]=sequence.markers.at(e.value).name;
                stream<<event.dump()<<'\n';
            }
            ensure(stream.good(),"Failed to write signal log");
        }
        signals.count=0;
    }
};

struct FeedbackStats {
    uint64_t requested{},submitted{},limited{},failed{};
    template<class Send>
    void dispatch(Send&& send,const Sequence& seq,const EventBatch& signals,double earliest){
        if(seq.pulses.empty())return;
        // Merge coincident requests by hand. Multiple rules at the same
        // presentation instant can produce at most one device call per hand.
        const Pulse* selected[2]{};
        for(size_t i=0;i<signals.count;++i){
            const auto& event=signals.items[i];
            if(event.at+1.e-9<earliest||event.cancelled)continue;
            for(const auto& rule:seq.pulses){
                if(event.type!=rule.on||(rule.on==EventType::Marker&&event.value!=rule.marker))continue;
                auto& candidate=selected[unsigned(rule.side)];
                if(!candidate||candidate->amplitude<rule.amplitude)candidate=&rule;
            }
        }
        for(auto* pulse:selected)if(pulse){
            ++requested;
            auto result=send(*pulse);
            submitted+=result==HapticResult::Submitted;limited+=result==HapticResult::Limited;
            failed+=result==HapticResult::Failed||result==HapticResult::Invalid;
        }
    }
};
} // namespace studio
