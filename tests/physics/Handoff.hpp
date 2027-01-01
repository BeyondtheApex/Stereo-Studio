#pragma once
#include "runtime/SimulationPipeline.hpp"
#include <functional>

namespace studio::test {
// The real scheduler, with a controllable producer and device operations.
class Handoff {
    struct Frame {
        std::function<void(Measure&,PhysicsRead&)> produce;
        std::function<void()> consume,prepare;
        std::optional<SimulationPipeline::Destination> next;
        bool uploaded{};
        void advance(){produce(next->value,next->sample);}
        void upload(){if(prepare)prepare();uploaded=true;}
        void record(){
            ensure(uploaded,"Unordered recording");
            consume();
        }
        void inspect(){ensure(uploaded,"Observer ran before upload");}
    };
    submission::Tasks<Frame> tasks;
    SimulationPipeline pipeline;
public:
    explicit Handoff(bool reverse=false){
        if(!reverse)submission::simulation(tasks);
        tasks.graph.task<&Frame::inspect>({"inspect",{"render.upload"},{"inspected"},
                                         {jobs::read("render.upload")}});
        submission::graphics(tasks);
        if(reverse)submission::simulation(tasks);
        tasks.graph.compile();
    }
    bool ready()const{return pipeline.ready();}
    Measure begin(uint64_t frame,FrameCost* costs){return pipeline.begin(frame,costs);}
    bool consume(const Measure& m,uint64_t epoch,double at,PhysicsRead& lease,double rate=120){
        return pipeline.consume(m,epoch,StepWindow::sample(at,rate),lease);
    }
    template<class A,class R> void run(Jobs& pool,Measure& now,uint64_t epoch,double at,
                                        A&& advance,R&& record,std::function<void()> upload={}){
        tasks.run(pool,pipeline,now,epoch,StepWindow::sample(at,120),{advance,record,std::move(upload)});
    }
};
} // namespace studio::test
