#pragma once
#include "CaptureReadback.hpp"
#include "SceneRenderer.hpp"
#include <array>
#include <memory>

namespace studio {

// A completed linear target can outlive the render set and the world that
// produced it. Only the mapped bytes and shutter metadata travel downstream.
// Main-thread state. Workers see the existing move-only CaptureReadback.
class DeferredOutput final {
public:
    struct Gap {
        CaptureFrame first;
        uint64_t count{},lastID{};
        void append(CaptureFrame&&,uint64_t n,uint64_t last)noexcept;
        void report(Capture&);
        void merge(Gap& tail)noexcept{
            if(tail.count){
                append(std::move(tail.first),tail.count,tail.lastID);
                tail.count=0;
            }
        }
    };
private:
    Gap leading_;
    struct Entry {
        Gap following;
        CaptureRing::Lease lease;
        CaptureFrame shot;
        uint64_t serial{},presentation{},sampleSerial{};
        bool ready{},cancelled{};
    };
    std::array<Entry,Frames+1> entries_{};
    std::array<Entry*,Frames> pending_{};
    OutputQueueStats stats_{};
    bool paused_{};
    Gap& preceding(uint64_t serial)noexcept;
    void release(Entry&);
public:
    DeferredOutput()=default;
    DeferredOutput(const DeferredOutput&)=delete;
    DeferredOutput& operator=(const DeferredOutput&)=delete;

    // Record owns its readback until successful queue submission. Failure
    // before that point drops the temporary reservation automatically.
    class Record final {
        DeferredOutput& owner_;
        Entry* destination_{};
        uint32_t slot_{};
        bool replay_{};
        Entry staged_;
        OutputRead read_{};
    public:
        Record(DeferredOutput&,CaptureRing&,Capture&,Device&,uint32_t slot,uint64_t serial,
               const gpu::outputs::Target*,uint32_t target,const ReadRequest&,const FrozenInfo* delayed=nullptr,
               CaptureVulkanDepth projection={});
        Record(const Record&)=delete;
        Record(Record&&)noexcept=default;
        Record& operator=(const Record&)=delete;
        const OutputRead& read()const noexcept{return read_;}
        void submitted(Gap* following=nullptr)noexcept;
    };

    void rejectAfterQueue(Gap& gap)noexcept{
        stats_.rejected+=gap.count;
        preceding(UINT64_MAX).merge(gap);
    }
    bool busy()const noexcept{return stats_.pending||leading_.count;}
    void retire(uint32_t slot,uint64_t serial,uint64_t version,bool discard=false);
    // One non-blocking handoff per display. Explicit shutdown drains all.
    void advance(Capture&,uint64_t serial,bool flush=false);
    void pause(bool value)noexcept{paused_=value;}
    bool cancel(uint64_t version);
    const OutputQueueStats& stats()const noexcept{return stats_;}
};
} // namespace studio
