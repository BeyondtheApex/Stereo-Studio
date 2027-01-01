#pragma once
#include "Presentation.hpp"
#include "bridge/scene/SceneRenderer.hpp"

namespace studio::submission {

// The device branch reads only this presentation. Its paired producer
// advances a different writer and returns a lease for a later sample.
struct Output {
    uint32_t slot;
    DrawState& draw;
    Viewport viewport;
    const ReadRequest& request;
    resources::Records records{};
};
struct Frame {
    SimulationSource source;
    const Inputs& inputs;
    SceneRenderer& renderer;
    CastView actors;
    Output output;
    Measure& current;
    std::optional<SimulationPipeline::Destination> next;
    std::optional<SceneRenderer::Prepared> prepared;

    void advance(){
        if(!next)return;
        auto observation=inputs;
        observation.desktop.timestamp=next->time.at;
        source.simulate(next->time,observation,next->value,next->sample);
    }
    void upload(){
        auto& draw=output.draw;
        ensure(draw.version==current.version,"Upload received a different presentation");
        prepared.emplace(renderer.prepare(output.slot,actors,draw,{},output.records));
        // Transfer only to the ticket that holds the matched version.
        draw.simulation.reset();
        draw.previous.reset();
    }
    void record(){
        ensure(prepared&&prepared->version()==current.version,"Recording lacks the current upload");
        // The writer's foreground cutoff is the last draw return in
        // every clock domain. The producer still owns rt_active.
        auto timing=current.costs?&current.costs->realtime:nullptr;
        if(timing)timing->drawBeginNs=RealtimeCost::stamp(Clock::now());
        renderer.draw(std::move(*prepared),output.viewport,output.request);
        if(timing)timing->drawEndNs=RealtimeCost::stamp(Clock::now());
    }
};

inline auto compile(bool forecast){
    auto plan=std::make_unique<Tasks<Frame>>();
    if(forecast)simulation(*plan);
    graphics(*plan);
    plan->graph.compile();
    return plan;
}

} // namespace studio::submission
