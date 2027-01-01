#pragma once
#include "physics/Physics.hpp"
#include "gpu/CalibratedClock.hpp"
#include <chrono>
#include <iomanip>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace studio {
// Diagnostic only. One simulation writer at a time, including across resets.
// The owner reads these rows only after stopping the last simulation epoch.
// Saturation is observable, never backpressure on either runtime thread.
class RealtimeTrace final {
public:
    using Time=std::chrono::steady_clock::time_point;
    struct Parking {
        uint64_t observations{},notifications{},timers{},inputWaitNs{},timerWaitNs{};
    };
    struct Producer {
        uint64_t submits{},lockNs{},submitNs{},sdkWaitNs{},hostWaitNs{};
    };
    struct Device {
        uint64_t start{},finish{},summary{};
        size_t offset{};
        uint32_t measured{},available{},submissions{},bits{};
        float period{};
        bool calibrated{},publication{},rigidOnly{};
        double sdkMs{};
    };
    struct Row {
        uint64_t epoch{},world{},generation{},tick{},sequence{},sourceFrame{};
        Time deadline{},started{},solved{},ready{},returned{};
        Time offered{},taken{},locked{},installed{};
        Parking parking;
        Producer producer;
        uint64_t queries{},waits{},timeouts{};
        Device device;
    };
private:
    std::vector<Row> rows;
    std::vector<PhysicsInterval> ranges;
    size_t populated{};
    uint64_t attempts{};
    static int64_t ns(Time t)noexcept{
        return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
    }
public:
    // Just over four minutes at 120 steps/s. No growth or I/O while playing.
    explicit RealtimeTrace(size_t capacity=32768):rows(capacity),ranges(capacity*8){}
    // No device query here. Read the SDK's bounded copy on the producer,
    // never on the thread selecting the displayed snapshot.
    void device(Row& row,const Physics& solver)noexcept{
        const auto& p=solver.lastPublish();
        auto& d=row.device;
        d.start=p.beginTicks;d.finish=p.readyTicks;d.summary=p.summaryStartTicks;
        d.rigidOnly=p.path==PhysicsPublishPath::BodyPoses;
        d.bits=p.timestampValidBits;d.period=p.timestampPeriodNs;
        d.calibrated=p.calibratedTimestamps;
        d.publication=p.readyValid&&p.generation==row.generation&&p.tick==row.tick&&
                      (p.path==PhysicsPublishPath::Solve || d.rigidOnly);
        d.submissions=p.sdkWaits;
        d.measured=p.sdkTimedSubmissions;
        d.sdkMs=p.sdkGpuMs;
        d.offset=populated;
        if(!d.measured||d.measured>ranges.size()-populated||p.tick!=row.tick||
           p.generation!=row.generation)return;
        if(solver.lastComputeIntervals(std::span(ranges).subspan(populated,d.measured))){
            d.available=d.measured;
            populated+=d.available;
        }
    }
    Row* begin(uint64_t epoch,uint64_t world,uint64_t generation,uint64_t tick,
               uint64_t frame,Time deadline,Time started)noexcept{
        const auto index=attempts++;
        if(index>=rows.size())return nullptr;
        auto& row=rows[size_t(index)];
        row={epoch,world,generation,tick,0,frame,deadline,started};
        return &row;
    }
    uint64_t count()const noexcept{return attempts;}
    uint64_t dropped()const noexcept{return attempts>rows.size()?attempts-rows.size():0;}
    static void writeCalibration(const std::filesystem::path& file,Calibration start,Calibration end){
        std::ofstream out(file);
        out<<"sample,tick,host,hz,bound_ns,start_ns,finish_ns\n";
        auto emit=[&](const char* name,Calibration c){
            out<<name<<','<<c.ticks<<','<<c.host<<','<<c.hz<<','<<c.deviation
               <<','<<c.startNs<<','<<c.endNs<<'\n';
        };
        emit("start",start);emit("end",end);
        out.close();
        if(!out)throw std::runtime_error("Writing device calibration failed");
    }
    void writeDevice(const std::filesystem::path& file)const{
        std::ofstream out(file);
        if(!out)throw std::runtime_error("Cannot open device timing trace");
        // One summary per attempt, including cancelled or unmeasured work.
        // Leave holes explicit. Each SDK interval is independent of the
        // publication command and of any unsampled queue gaps between them.
        out<<"index,total,epoch,world,generation,tick,sequence,source_frame,submits,"
             "sdk_waits,sdk_timed,sdk_available,sdk_ms,bits,period_ns,calibrated,"
             "publication_start,publication_end,publication_kind,summary_start,sdk_intervals\n"<<std::setprecision(12);
        for(size_t i=0;i<rows.size()&&i<attempts;++i){
            const auto& r=rows[i];
            const auto& d=r.device;
            out<<i<<','<<attempts<<','<<r.epoch<<','<<r.world<<','<<r.generation<<','<<r.tick
               <<','<<r.sequence<<','<<r.sourceFrame<<','<<r.producer.submits<<','<<d.submissions
               <<','<<d.measured<<','<<d.available<<','<<d.sdkMs<<','<<d.bits<<','<<d.period
               <<','<<d.calibrated<<',';
            if(d.publication)out<<d.start;
            out<<',';
            if(d.publication)out<<d.finish;
            out<<',';
            if(d.publication)out<<(d.rigidOnly ? "rigid" : "scene");
            out<<',';
            if(d.publication&&!d.rigidOnly)out<<d.summary;
            out<<',';
            for(size_t n=0;n<d.available;++n){
                const auto& interval=ranges[d.offset+n];
                if(n)out<<' ';
                out<<interval.beginTicks<<'-'<<interval.endTicks;
            }
            out<<'\n';
        }
        out.close();
        if(!out)throw std::runtime_error("Writing device timing trace failed");
    }
    void write(const std::filesystem::path& metrics)const{
        std::ofstream out(metrics);
        if(!out)throw std::runtime_error("Cannot open realtime step trace");
        // Include the total on every row so even a truncated or over-capacity
        // file cannot be reported as a complete trace.
        out<<"index,total,epoch,world,generation,tick,sequence,source_frame,"
              "deadline_ns,start_ns,solved_ns,ready_ns,return_ns,"
              "offered_ns,taken_ns,locked_ns,installed_ns,observations,notifications,timers,"
              "input_wait_ns,timer_wait_ns,submits,queue_lock_ns,queue_submit_ns,sdk_wait_ns,host_wait_ns,"
              "queries,waits,timeouts\n";
        for(size_t i=0;i<rows.size()&&i<attempts;++i){
            const auto& r=rows[i];
            out<<i<<','<<attempts<<','<<r.epoch<<','<<r.world<<','<<r.generation<<','<<r.tick
               <<','<<r.sequence<<','<<r.sourceFrame<<','<<ns(r.deadline)<<','<<ns(r.started)
               <<','<<ns(r.solved)<<','<<ns(r.ready)<<','<<ns(r.returned)
               <<','<<ns(r.offered)<<','<<ns(r.taken)<<','<<ns(r.locked)<<','<<ns(r.installed)
               <<','<<r.parking.observations<<','<<r.parking.notifications<<','<<r.parking.timers
               <<','<<r.parking.inputWaitNs<<','<<r.parking.timerWaitNs
               <<','<<r.producer.submits<<','<<r.producer.lockNs<<','<<r.producer.submitNs
               <<','<<r.producer.sdkWaitNs<<','<<r.producer.hostWaitNs
               <<','<<r.queries<<','<<r.waits<<','<<r.timeouts<<'\n';
        }
        out.close();
        if(!out)throw std::runtime_error("Writing realtime step trace failed");
    }
};
} // namespace studio
