#pragma once
#include "Launch.hpp"
#include "bridge/scene/SceneRenderer.hpp"
#include <rigtorp/SPSCQueue.h>
#include <semaphore>
#include <thread>
#include <iomanip>
#include <cmath>

namespace studio {
// Only the optional metrics stream owns this writer. It receives value copies
// and immutable graph labels. The device owner never performs a file write,
// waits for storage, or loans a frame slot to the I/O thread.
class MetricWriter final {
public:
    struct Sample {
        Measure cpu{};
        RenderTiming gpu{};
        Clock::time_point start{};
        int64_t retired{};
        FrameCost detail{};
    };
private:
    rigtorp::SPSCQueue<Sample*> queue;
    // One extra staging slot. The consumer keeps its slot in the queue until
    // formatting finishes. The producer advances only on a successful push.
    std::vector<Sample> storage;
    size_t next{};
    uint64_t dropped{};
    std::counting_semaphore<> ready{0};
    std::exception_ptr failed;
    std::jthread writer;
    void join(){
        if(!writer.joinable())return;
        ready.release();
        writer.join();
    }
public:
    template<class Write>
    MetricWriter(size_t limit,size_t stages,size_t submits,Write write)
        :queue(limit),storage(queue.capacity()+1){
        for(auto& packet:storage){
            packet.detail.jobs.nodes.reserve(stages);
            packet.detail.pipeline.work.nodes.reserve(submits);
        }
        writer=std::jthread([this,write=std::move(write)]{
            try{
                for(;;){
                    ready.acquire();
                    auto* current=queue.front();
                    if(!current)break; // one extra wake after the last enqueue
                    write(std::as_const(**current));
                    queue.pop();
                }
            }catch(...){failed=std::current_exception();}
        });
    }
    ~MetricWriter(){join();}
    void record(const Measure& m,const RenderTiming& timing,Clock::time_point start,int64_t retired){
        auto& packet=storage[next];
        packet.cpu=m;
        packet.gpu=timing;
        packet.start=start;
        packet.retired=retired;
        if(m.costs){
            packet.detail=*m.costs;
            packet.cpu.costs=&packet.detail;
        }
        if(!queue.try_push(&packet)){++dropped;return;}
        if(++next==storage.size())next=0;
        ready.release();
    }
    uint64_t missing()const noexcept{return dropped;}
    size_t capacity()const noexcept{return queue.capacity();}
    void finish(){
        join();
        if(failed)std::rethrow_exception(failed);
        if(dropped)throw std::runtime_error("Frame metrics overflow, missing "+std::to_string(dropped)+" rows");
    }
};

struct Metrics {
    struct Row{
        struct {double ms,wait,physics,motion;} cpu;
        struct {double total,skin,shadow,scene,post,filter;} gpu;
    };
    std::array<FrameCost,Frames> costs{};
    size_t cursor{},capacity{},measurements{};
    bool profile{};
    jobs::FrameProfile::Schema columns,submission;
    uint64_t totalUploaded{},totalReadback{},totalOver{};
    std::vector<Row> rows;
    std::ofstream csv;
    double beginSeconds=0;
    uint32_t warmup{};
    double target=90;
    std::unique_ptr<MetricWriter> writer;
    bool recording()const noexcept{return bool(writer);}
    explicit Metrics(const Options& o):profile(o.profile),warmup(o.warmup),target(o.fps){
        if(!o.metrics.empty()){
            fs::create_directories(o.metrics.parent_path());
            csv.open(o.metrics);
            ensure(csv.good(),"Cannot open metric output");
            csv<<"frame,tick,version,time_s,frame_ms,wait_ms,physics_ms,animation_ms,submit_ms,gpu_ms,skin_ms,shadow_ms,surface_ms,style_ms,read_ms,display_ms,draws,target_x,target_y,target_z,hand_x,hand_y,hand_z,palm_x,palm_y,palm_z,prop_x,prop_y,prop_z,grip,grabbed,hand_table,valid,presentation,presented,input_s,animation_s,sim_s,display_s,xr_predicted_ns,sample_s,photo,owner,body_id,input_age_ms,prepare_ms,forkjoin_ms,pelvis_dx,pelvis_dy,pelvis_dz,tilt_x,tilt_y,tilt_z,foot_dx,foot_dy,foot_dz,support_margin,step_phase,sim_steps,render_upload_bytes,render_readback_bytes,desktop_event_to_submit_ms,left_owner,left_grip,left_palm_x,left_palm_y,left_palm_z,contacts_sampled,host_steps,device_steps,unpublished_steps,hand_enabled,prop_enabled,actors,pose_stage_ms,exposure_taps,exposure_writes,exposure_gpu_ms,filter_ms,filter_draws,target_pose_reads,target_host_bytes,frame_start_ns,loop_reset_ms,user_compute_ms";

            csv<<std::setprecision(9);
        }
        capacity=o.frames?std::min<size_t>(o.frames,250000):32768;
        rows.reserve(capacity);
    }
    void describe(jobs::FrameProfile::Schema schema,jobs::FrameProfile::Schema device) {
        if(!csv.is_open())return;
        if(profile){
            columns=std::move(schema);
            submission=std::move(device);
            csv<<FrameCost::header<<SimulationCost::header<<PipelineCost::header<<PresentationCost::header<<ControlCost::header;
            jobs::FrameProfile::header(csv,*columns);
            jobs::FrameProfile::header(csv,*submission,"submit_");
            csv<<SimulationCost::retentionHeader<<RealtimeCost::header;
            csv<<",cadence_cycle,cadence_ordinal,cadence_skipped,cadence_hz,cadence_late_ms,camera_key,camera_action";
            csv<<",gpu_start_ticks,gpu_end_ticks,gpu_timestamp_bits,gpu_period_ns,gpu_calibrated,gpu_peer,"
                 "frozen_live,frozen_held_bytes,frozen_version,frozen_first,frozen_next,frozen_budget_us,"
                 "frozen_paused,frozen_rejected,retire_ns";
            for(auto& cost:costs){
                cost.jobs.nodes.reserve(columns->size());
                cost.pipeline.work.nodes.reserve(submission->size());
            }
        }
        csv<<",frozen_copy_bytes,frozen_copy_ms,frozen_replay_ms\n";
        writer=std::make_unique<MetricWriter>(256,columns?columns->size():0,submission?submission->size():0,
            [this](const MetricWriter::Sample& row){write(row);});
    }
    std::array<Measure,Frames> cpu{};
    std::array<Clock::time_point,Frames> started{};
    uint64_t last=UINT64_MAX;
    FrameCost* begin(uint32_t slot){
        if(!profile)return nullptr;
        auto reusable=std::move(costs[slot].jobs.nodes);
        auto device=std::move(costs[slot].pipeline.work.nodes);
        costs[slot]={};
        reusable.clear();
        costs[slot].jobs.nodes=std::move(reusable);
        device.clear();
        costs[slot].pipeline.work.nodes=std::move(device);
        return &costs[slot];
    }
    void write(const MetricWriter::Sample& row){
        const auto& m=row.cpu;
        const auto& timing=row.gpu;
        const auto retired=row.retired;
        csv<<m.frame<<','<<m.tick<<','<<m.version<<','<<m.time<<','<<m.ms<<','<<m.wait<<','<<m.physics<<','<<m.motion<<','<<m.record<<','
           <<timing.total<<','<<timing.skin<<','<<timing.shadow<<','<<timing.scene<<','<<timing.post<<','<<timing.copy<<','<<timing.display<<','<<timing.draws;
        for(auto v:{m.target,m.hand,m.palm,m.prop})csv<<','<<v.x<<','<<v.y<<','<<v.z;
        csv<<','<<m.grip<<','<<m.grab<<','<<m.contact<<','<<m.valid
           <<','<<m.presentation<<','<<m.presented<<','<<m.inputSeconds<<','<<m.animationSeconds<<','<<m.simulationSeconds<<',';
        if(m.presented)csv<<m.displaySeconds;
        csv<<','<<m.predictedNs<<',';
        if(m.photo)csv<<m.sampleSeconds;
        csv<<','<<m.photo<<','<<m.owner<<','<<m.bodyId<<','<<m.inputAgeMs<<','<<m.prepareMs<<','<<m.jobsMs;
        for(auto v:{m.balance,m.tilt,m.stepFoot})csv<<','<<v.x<<','<<v.y<<','<<v.z;
        csv<<','<<m.balanceMargin<<','<<m.stepPhase<<','<<m.simSteps<<','<<timing.uploadBytes<<','<<timing.readbackBytes<<',';
        if(m.inputEventMs>=0)csv<<m.inputEventMs;
        csv<<','<<m.leftOwner<<','<<m.leftGrip<<','<<m.leftPalm.x<<','<<m.leftPalm.y<<','<<m.leftPalm.z;
        csv<<','<<m.contactSampled<<','<<m.hostSamples<<','<<m.deviceOnly<<','<<m.advanceOnly<<','<<m.handEnabled<<','<<m.propEnabled<<','<<m.actorCount<<','<<m.poseWallMs
           <<','<<m.exposureTaps<<','<<m.exposureWrites<<','<<timing.exposure<<','<<timing.filter<<','<<timing.filterDraws<<','<<m.targetReads<<','<<m.targetBytes;
        const auto stamp=row.start.time_since_epoch();
        csv<<','<<std::chrono::duration_cast<std::chrono::nanoseconds>(stamp).count()<<','<<m.loopResetMs<<','<<timing.userCompute;
        if(m.costs){
            m.costs->write(csv,timing.rawTicks,timing.total>=0);
            m.costs->simulation.write(csv);
            m.costs->pipeline.write(csv);
            m.costs->presentation.write(csv,timing.interpolation);
            m.costs->controls.write(csv);
            m.costs->jobs.write(csv,*columns);
            m.costs->pipeline.work.write(csv,*submission);
            m.costs->simulation.writeRetention(csv);
            m.costs->realtime.write(csv);
            const auto& due=m.costs->cadence;
            csv<<','<<due.cycle<<','<<due.ordinal<<','<<due.skipped<<','<<due.rate<<','<<due.delay*1.e3
               <<','<<m.costs->cameraKey<<','<<m.costs->cameraAction;
            const auto& d=timing.deferred;
            csv<<','<<timing.rawTicks.front()<<','<<timing.endTicks<<','<<timing.timestampBits
               <<','<<timing.periodNs<<','<<timing.calibrated<<','<<timing.separateProducer
               <<','<<d.count<<','<<d.heldBytes<<','<<d.version<<','<<d.first<<','<<d.next
               <<','<<d.limitUs<<','<<d.paused<<','<<d.rejected<<','<<retired;
        }
        csv<<','<<timing.frozenBytes<<','<<timing.frozenCopy<<','<<timing.frozenRaster<<'\n';
    }
    void retire(const RenderTiming& timing){
        if(!timing.draws||timing.frame==last)return;
        last=timing.frame;
        auto& m=cpu[timing.frame%Frames];
        if(timing.frame!=m.frame)return;
        if(writer)writer->record(m,timing,started[timing.frame%Frames],profile?RealtimeCost::stamp(Clock::now()):0);
        if(m.frame>=warmup){
            ++measurements;totalUploaded+=timing.uploadBytes;totalReadback+=timing.readbackBytes;
            totalOver+=m.ms>1000./target;
            Row sample{{m.ms,m.wait,m.physics,m.motion},{timing.total,timing.skin,timing.shadow,timing.scene,timing.post,timing.filter}};
            if(rows.size()<capacity)rows.push_back(sample);
            else {rows[cursor]=sample;cursor=(cursor+1)%capacity;}
        }
    }
    void report(){
        if(writer){
            writer->finish();
            writer.reset();
            csv.flush();
            ensure(csv.good(),"Writing metrics failed");
        }
        std::cout<<"render_traffic measured="<<measurements<<" sample_window="<<rows.size()<<" over_period="<<totalOver
                 <<" upload_bytes="<<totalUploaded<<" readback_bytes="<<totalReadback<<"\n";
        if(rows.empty()){std::cout<<"no measured samples\n";return;}
        auto describe=[&](const char* label,auto f){
            std::vector<double> data;double sum=0;int miss=0;
            for(auto& r:rows){auto x=f(r);if(x>=0){data.push_back(x);sum+=x;if(x>1000./target)++miss;}}
            if(data.empty()){std::cout<<label<<" timing unavailable\n";return;}
            std::sort(data.begin(),data.end());
            auto p=[&](double q){return data[size_t(std::ceil(q*data.size()))-1];};
            std::printf("%s n=%zu mean=%.4f p50=%.4f p95=%.4f p99=%.4f max=%.4f over_period=%d\n",
                label,data.size(),sum/data.size(),p(.5),p(.95),p(.99),data.back(),miss);
        };
        describe("frame_ms",[](auto& r){return r.cpu.ms;});
        describe("wait_ms",[](auto& r){return r.cpu.wait;});
        describe("physics_ms",[](auto& r){return r.cpu.physics;});
        describe("animation_ms",[](auto& r){return r.cpu.motion;});
        describe("gpu_ms",[](auto& r){return r.gpu.total;});
        describe("skin_ms",[](auto& r){return r.gpu.skin;});
        describe("shadow_ms",[](auto& r){return r.gpu.shadow;});
        describe("surface_ms",[](auto& r){return r.gpu.scene;});
        describe("filter_ms",[](auto& r){return r.gpu.filter;});
        describe("style_ms",[](auto& r){return r.gpu.post;});
    }
};
} // namespace studio
