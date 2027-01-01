#pragma once
#include "physics/SimulationStream.hpp"
#include "jobs/FrameProfile.hpp"
#include "TimeDomain.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <ostream>
#include <string_view>
namespace studio {
// Copy identities and counters in the protected producer phase. Delayed CSV
// retirement must not inspect a newer world or keep the borrowed slot alive.
struct SimulationCost {
    uint64_t world{},sequence{},generation{},tick{};
    uint32_t slot{},contactReads{};
    bool deviceSolved{};
    PhysicsStreamStats pool{};
    bool reused{};
    double ageMs{};
    void record(const PhysicsSample& sample,const PhysicsStreamStats& stats,bool reuse,double age){
        world=sample.world;deviceSolved=sample.state.gpu.deviceSolved;
        sequence=sample.sequence;generation=sample.state.generation;tick=sample.state.tick;slot=sample.slot;
        pool=stats;reused=reuse;ageMs=age;
    }
    static constexpr std::string_view header=
        ",sim_sequence,sim_generation,sim_tick,sim_slot,sim_capacity,sim_pinned,sim_available"
        ",sim_pressure,sim_reused,sim_advanced,sim_rejected,sim_age_ms"
        ",sim_world,sim_pose_stride,sim_contact_pose_reads,sim_contact_host_bytes";
    static constexpr std::string_view retentionHeader=
        ",sim_pinned_bytes,sim_pinned_pose_bytes,sim_pinned_pad_bytes,sim_pinned_fluid_bytes";
    void writeRetention(std::ostream& os)const{
        os<<','<<pool.pinnedBytes<<','<<pool.pinnedChannels[PhysicsSample::Pose]
          <<','<<pool.pinnedChannels[PhysicsSample::Pad]<<','<<pool.pinnedChannels[PhysicsSample::Fluid];
    }
    void write(std::ostream& os)const{
        os<<','<<sequence<<','<<generation<<','<<tick<<','<<slot<<','<<pool.slots<<','<<pool.pinned
          <<','<<pool.available<<','<<pool.pressure<<','<<reused<<','<<pool.advanced<<','<<pool.rejected
          <<','<<ageMs<<','<<world<<','<<sizeof(RigidPose)<<','<<contactReads<<','<<(deviceSolved?contactReads*sizeof(RigidPose):0);
    }
};

// Solved and presented samples have different clocks. A raw publication
// has a single endpoint, with zero low sequence and an alpha of one.
struct PresentationCost {
    uint64_t low{},high{},tick{},bytes{};
    uint32_t channels{};
    double fraction=1,ageMs{};
    PhysicsMatch match=PhysicsMatch::Empty;
    void record(const PhysicsRead& read,const PhysicsBracket& interval,double at,double rate,
                const std::array<bool,PhysicsSample::Count>& selected) {
        if(!read)return;
        high=read->sequence;
        tick=read->state.tick;
        match=interval.match;
        if(match==PhysicsMatch::Between){
            for(size_t i=0;i<selected.size();++i)if(selected[i]&&read->buffers[i].bytes){
                bytes+=read->buffers[i].bytes;
                channels|=1u<<i;
            }
            if(!bytes)match=PhysicsMatch::Exact;
        }
        if(match==PhysicsMatch::Between){
            low=interval.a->sequence;
            tick=interval.a->state.tick;
            fraction=interval.alpha;
        }
        const auto seconds=(double(tick)+(low?fraction:0))/rate;
        ageMs=std::max(0.,(at-seconds)*1000.);
    }
    static constexpr std::string_view header=
        ",sim_display_low,sim_display_high,sim_display_tick,sim_display_fraction,sim_display_age_ms,sim_display_match"
        ",sim_blend_output_bytes,sim_blend_gpu_ms,sim_blend_channels";
    void write(std::ostream& os,double gpu)const{
        os<<','<<low<<','<<high<<','<<tick<<','<<fraction<<','<<ageMs<<','<<int(match)<<','<<bytes<<','<<gpu<<','<<channels;
    }
};

struct ControlCost {
    uint32_t previous{},released{};
    bool pending{};
    double maxAgeMs{};
    static constexpr std::string_view header=
        ",fixed_previous_steps,fixed_latched_releases,fixed_release_pending,fixed_max_input_age_ms";
    void write(std::ostream& os)const {
        os<<','<<previous<<','<<released<<','<<pending<<','<<maxAgeMs;
    }
};

// Times relative to the CPU graph dispatch that recorded the current sample.
// The simulation work itself belongs to the next sample's profiling row.
struct PipelineCost {
    jobs::FrameProfile work;
    jobs::Timing producer{},recorder{};
    int64_t dispatch{},overlap{},tail{};
    uint64_t nextFrame{},nextTick{};
    bool received{};
    void complete(uint32_t advance,uint32_t record,uint64_t frame,uint64_t tick){
        dispatch=work.dispatch;nextFrame=frame;nextTick=tick;
        producer=work.nodes.at(advance);
        recorder=work.nodes.at(record);
        overlap=std::max<int64_t>(0,std::min(producer.end,recorder.end)-std::max(producer.start,recorder.start));
        tail=std::max<int64_t>(0,producer.end-recorder.end);
    }
    static constexpr std::string_view header=
        ",sim_received,sim_next_frame,sim_next_tick,sim_batch_ns,sim_overlap_ns,sim_tail_ns"
        ",sim_next_start_ns,sim_next_end_ns,sim_next_workers,sim_record_start_ns,sim_record_end_ns,sim_record_workers";
    void write(std::ostream& os)const{
        os<<','<<received<<','<<nextFrame<<','<<nextTick<<','<<dispatch<<','<<overlap<<','<<tail;
        for(const auto* node:{&producer,&recorder})os<<','<<node->start<<','<<node->end<<','<<node->workers;
    }
};
// Absolute steady-clock times allow intervals to be joined across rows.
// Writer timestamps describe the selected version only. Count a given
// (world,generation,tick) once, even when several frames reuse it.
struct RealtimeCost {
    bool active{},inputFull{};
    uint32_t selection{};
    uint64_t sourceFrame{},lag{},skipped{};
    double acquireMs{},signalMs{},lateMs{};
    int64_t beginNs{},endNs{},drawBeginNs{},drawEndNs{};
    static int64_t stamp(std::chrono::steady_clock::time_point t)noexcept{
        return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
    }
    static constexpr std::string_view header=
        ",rt_active,rt_result,rt_source_frame,rt_lag_ticks,rt_skipped_total,rt_input_full"
        ",rt_acquire_ms,rt_signal_ms,rt_late_ms,rt_step_start_ns,rt_ready_ns,rt_draw_start_ns,rt_draw_end_ns";
    void write(std::ostream& os)const{
        os<<','<<active<<','<<selection<<','<<sourceFrame<<','<<lag<<','<<skipped<<','<<inputFull
          <<','<<acquireMs<<','<<signalMs<<','<<lateMs<<','<<beginNs<<','<<endNs<<','<<drawBeginNs<<','<<drawEndNs;
    }
};

// A single display or exposure may contain zero, one or many solves. Sum the
// work, but correlate only its latest publication.
struct FrameCost {
    PeriodicSample cadence{};
    bool cameraKey{},cameraAction{};
    RealtimeCost realtime{};
    PipelineCost pipeline{};
    PresentationCost presentation{};
    ControlCost controls{};
    jobs::FrameProfile jobs{};
    SimulationCost simulation{};
    PhysicsPublishMetrics total{};
    uint32_t solves{},records{};
    void record(const PhysicsPublishMetrics& p,uint32_t slot,const PhysicsState& snapshot,bool stepped=true){
        ++records;solves+=stepped;
        total.path=p.path;total.slot=p.slot;total.tick=p.tick;total.generation=p.generation;
        total.timestampPeriodNs=p.timestampPeriodNs;total.timestampValidBits=p.timestampValidBits;
        total.beginTicks=p.beginTicks;total.summaryStartTicks=p.summaryStartTicks;total.readyTicks=p.readyTicks;
        total.calibratedTimestamps=p.calibratedTimestamps;
        total.readyValid=p.readyValid&&p.path==PhysicsPublishPath::Solve&&p.slot==slot
            &&p.tick==snapshot.tick&&p.generation==snapshot.generation
            &&p.timestampValidBits>0&&p.timestampValidBits<=64&&p.timestampPeriodNs>0;
        total.queueSubmissions+=p.queueSubmissions;total.solveSubmissions+=p.solveSubmissions;
        total.publishSubmissions+=p.publishSubmissions;total.sdkWaits+=p.sdkWaits;
        total.sdkTimedSubmissions+=p.sdkTimedSubmissions;
        total.sdkGpuMs+=p.sdkGpuMs;total.sdkWaitMs+=p.sdkWaitMs;
        total.hostWaits+=p.hostWaits;total.poseBytes+=p.poseBytes;total.contactBytes+=p.contactBytes;
        total.loadRequestMs+=p.loadRequestMs;
        total.jointReports+=p.jointReports;total.jointBytes+=p.jointBytes;total.jointRequestMs+=p.jointRequestMs;
        total.snapshotBytes+=p.snapshotBytes;total.hostBytes+=p.hostBytes;
        total.queueLockMs+=p.queueLockMs;total.queueSubmitMs+=p.queueSubmitMs;
        total.simulateMs+=p.simulateMs;total.fetchMs+=p.fetchMs;total.particleFetchMs+=p.particleFetchMs;
        total.prepareMs+=p.prepareMs;total.poseMs+=p.poseMs;total.contactMs+=p.contactMs;
        total.summarySubmitMs+=p.summarySubmitMs;total.waitMs+=p.waitMs;total.consumeMs+=p.consumeMs;
        total.summaryGpuMs+=p.summaryGpuMs;total.snapshotGpuMs+=p.snapshotGpuMs;
    }
    static constexpr std::string_view header=
        ",px_records,px_solves,px_path,px_generation,px_tick,px_slot,px_submits,px_solve_submits,px_publish_submits"
        ",px_sdk_waits,px_host_waits,px_pose_bytes,px_contact_bytes,px_snapshot_bytes,px_host_bytes"
        ",px_lock_ms,px_submit_ms,px_simulate_ms,px_fetch_ms,px_particle_fetch_ms,px_prepare_ms"
        ",px_pose_ms,px_contact_ms,px_summary_submit_ms,px_wait_ms,px_consume_ms,px_summary_gpu_ms,px_snapshot_gpu_ms"
        ",px_to_graphics_ms,px_to_shadow_ms,px_to_surface_ms,px_joint_reports,px_joint_bytes,px_joint_request_ms,px_load_request_ms"
        ",px_sdk_timed,px_sdk_gpu_ms,px_sdk_wait_ms";
    double gap(uint64_t stamp)const{
        return total.delayToMs(stamp);
    }
    void write(std::ostream& os,const std::array<uint64_t,3>& raw,bool valid)const{
        const auto& p=total;
        os<<','<<records<<','<<solves<<','<<int(p.path)<<','<<p.generation<<','<<p.tick<<','<<p.slot
          <<','<<p.queueSubmissions<<','<<p.solveSubmissions<<','<<p.publishSubmissions
          <<','<<p.sdkWaits<<','<<p.hostWaits<<','<<p.poseBytes<<','<<p.contactBytes<<','<<p.snapshotBytes<<','<<p.hostBytes
          <<','<<p.queueLockMs<<','<<p.queueSubmitMs<<','<<p.simulateMs<<','<<p.fetchMs<<','<<p.particleFetchMs
          <<','<<p.prepareMs<<','<<p.poseMs<<','<<p.contactMs<<','<<p.summarySubmitMs<<','<<p.waitMs<<','<<p.consumeMs
          <<','<<p.summaryGpuMs<<','<<p.snapshotGpuMs;
        for(auto stamp:raw){
            os<<',';
            if(valid&&p.readyValid){double elapsed=gap(stamp);if(elapsed>=0)os<<elapsed;}
        }
        os<<','<<p.jointReports<<','<<p.jointBytes<<','<<p.jointRequestMs<<','<<p.loadRequestMs
          <<','<<p.sdkTimedSubmissions<<','<<p.sdkGpuMs<<','<<p.sdkWaitMs;
    }
};
} // namespace studio
