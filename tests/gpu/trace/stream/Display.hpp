#pragma once
#include "Geometry.hpp"
#include "core/Digest.hpp"
#include "../../QueueGate.hpp"
#include <iostream>

namespace stream {
struct Cost {
    double paint{},shape{},display{};
};
struct Display {
    Device& device;
    const Plan& plan;
    bool timing;
    uint32_t prior,output,history,width,height;
    Palette palette;
    Geometry geometry;
    Table initial;
    Input seed,previous;
    Executor renderer;
    std::array<Receipt,slots> receipts{};
    uint64_t inspected{};

    Display(Device& d,PipelineCache& cache,Queue owner,const Plan& program,bool ticks,std::string_view motion)
        :device(d),plan(program),timing(ticks),prior(plan.input("prior")),
         output(plan.output("result")),history(plan.output("history")),palette(d,plan,ticks),
         geometry(d,owner,plan,ticks,motion),initial(d,plan,"prior",4,1),renderer(cache,plan,slots){
        const auto& image=plan.description().resources.at(plan.description().outputs.at(output).view.index);
        width=image.width;height=image.height;
        ensure(width/columns==height/rows&&width%columns==0&&height%rows==0&&image.layers==eyes,
               "Incorrect stereo tile extent");
        std::array<uint32_t,probes> empty{};
        seed=initial.write({1,1},std::as_bytes(std::span(empty))).value().records;
        if(timing)renderer.enableTiming();
    }

    using Inputs=std::array<Input,pages+2>;
    Inputs prepare(uint32_t frame,bool sparse){
        geometry.produce(frame);
        palette.upload(frame,sparse);
        Inputs inputs;
        for(size_t i=0;i<pages;++i)inputs[i]=palette.table[i]->input;
        inputs[pages]=geometry.supplied[frame%slots];
        return inputs;
    }
    void render(uint32_t frame,Inputs inputs,bool read){
        const uint32_t slot=frame%slots;
        inputs[pages+1]=frame%8?previous:seed;
        const std::array acceleration{geometry.snapshot(slot)};
        auto r=renderer.execute(slot,inputs,acceleration,read?HostCopies::Requested:HostCopies::Omit).value();
        previous=renderer.publish(r,history,prior);
        receipts[slot]=r;
    }

    // Exact independent coverage and age. The GPU additionally compares
    // all three ray consumers against the object id/depth raster at each probe.
    void compare(uint32_t frame){
        auto bytes=renderer.read(receipts[frame%slots],output).value();
        ensure(bytes.size()==size_t(width)*height*eyes*4,"Wrong stereo result length");
        uint32_t n=0;
        const uint32_t cell=width/columns;
        for(uint32_t eye=0;eye<eyes;++eye)for(uint32_t y=0;y<height;++y)for(uint32_t x=0;x<width;++x){
            const auto local=x+cell-eye*(cell/4);
            const auto sheet=(local/cell+pages-1)%pages;
            const bool visible=local%cell<3*cell/4&&y%cell<3*cell/4;
            const bool hit=eye||(x/cell+y/cell)%4!=0;
            const auto texel=visible?paint(sheet,latest(sheet,frame))&65535:0;
            const auto expected=texel|((hit?geometry.z(frame):0)<<16)|((frame%8+1)<<24);
            uint32_t actual{};
            std::memcpy(&actual,bytes.data()+4u*n++,4);
            if(actual!=expected){
                std::cerr<<"Frame "<<frame<<" view "<<eye<<" x "<<x<<" y "<<y
                         <<" got "<<std::hex<<actual<<" expected "<<expected<<std::dec<<'\n';
                throw std::runtime_error("Streamed output diverged from CPU");
            }
        }
        std::cout<<"image "<<frame<<' '<<assets::hexDigest(bytes)<<'\n';
        inspected+=n;
    }
    Cost retire(uint32_t frame,bool verify){
        const uint32_t slot=frame%slots;
        auto r=receipts[slot];
        STUDIO_VK(device.wait(r.point,10'000'000'000ull));
        ensure(renderer.ready(r),"Frame wait failed");
        if(verify)compare(frame);
        return {palette.retire(slot),geometry.retire(slot),timing?renderer.gpuMilliseconds(r).value():0};
    }
};

template<class F>void rejects(F f){
    try{f();}catch(const std::exception&){return;}
    throw std::runtime_error("Expected a rejected stream");
}

inline void textureChecks(Device& d,const Plan& plan){
    rejects([&]{TextureStream wrong(d,plan,"positions");});
    rejects([&]{TextureStream wrong(d,plan,"page.0",0);});
    TextureStream stream(d,plan,"page.0",2);
    Batch batch(d,d.graphQueue(),false);
    auto& graph=batch.graph;
    Graph other(d.graphQueue());
    std::vector<std::byte> pixels(stream.bytes());
    batch.begin(0);
    rejects([&]{stream.record(graph,0,pixels);});
    rejects([&]{stream.record(graph,1,std::span(pixels).subspan(1));});
    ensure(stream.record(graph,1,pixels),"Could not initialize a clean texture stream");
    rejects([&]{stream.record(graph,2,pixels);});
    rejects([&]{stream.cancel(other);});
    stream.cancel(graph);
    batch.commands.cancel();
    ensure(!batch.commands.pending(0),"Cancellation submitted texture commands");
    rejects([&]{stream.publish({});});

    gpu::test::QueueGate gate(d);
    gate.hold();
    batch.begin(0);
    ensure(stream.record(graph,1,pixels),"Cancellation consumed a texture version");
    auto a=batch.submit(0);
    auto first=stream.publish(a);
    batch.begin(1);
    ensure(stream.record(graph,2,pixels),"Second page unexpectedly blocked");
    auto b=batch.submit(1);
    rejects([&]{stream.publish(a);});
    rejects([&]{stream.cancel(graph);});
    auto second=stream.publish(b);
    ensure(!batch.commands.retire(0)&&!batch.commands.retire(1),"Retired texture commands before the gate");
    ensure(first.sample.image!=second.sample.image&&first.producer.origin==second.producer.origin&&
           first.producer.version==1&&second.producer.version==2,"Lost texture identity");
    batch.begin(2);
    ensure(!stream.record(graph,3,pixels),"Overwrote a retained page");
    first={};
    ensure(!stream.record(graph,3,pixels),"Overwrote an unretired texture upload");
    gate.afterSubmit();gate.release();
    STUDIO_VK(d.wait(b,10'000'000'000ull));
    batch.retire(0);batch.retire(1);
    rejects([&]{stream.record(graph,2,pixels);});
    ensure(stream.record(graph,3,pixels),"Both idle and unleased texture was not reused");
    auto c=batch.submit(2);
    auto latest=stream.publish(c);
    ensure(latest.producer.generation!=second.producer.generation&&
           latest.producer.ready==c&&stream.costs().uploadBytes==3*stream.bytes(),
           "Inconsistent texture publication or canceled bytes");
    std::cout<<"textures slots=2 publications=3 busy=2 canceled=1\n";
}

inline void changeSize(Device& d,Queue owner,const Plan& oldPlan,const Plan& newPlan){
    PipelineCache cache(d);
    Display old(d,cache,owner,oldPlan,false,"moving");
    Display next(d,cache,owner,newPlan,false,"update");
    ensure(!next.renderer.costs().pipelineBuilds&&next.renderer.costs().pipelineHits==newPlan.workCount(),
           "Texture size invalidated unrelated pipelines");
    auto a=old.prepare(0,true),b=old.prepare(1,true),c=next.prepare(0,true);
    gpu::test::QueueGate gate(d);
    gate.hold();
    old.render(0,std::move(a),true);
    old.render(1,std::move(b),true);
    next.render(0,std::move(c),true);
    ensure(!old.renderer.ready(old.receipts[1])&&!next.renderer.ready(next.receipts[0])&&
           old.geometry.scenes[1]->busy(),"A gated image or hierarchy was released early");
    rejects([&]{old.geometry.produce(1);});
    auto bad=old.palette.table[0]->input;
    bad.port=next.plan.input("page.0");
    rejects([&]{next.renderer.inputReady(bad);});
    bad=next.palette.table[0]->input;
    bad.port=old.plan.input("page.0");
    rejects([&]{old.renderer.inputReady(bad);});
    gate.afterSubmit();
    gate.release();
    next.retire(0,true);
    old.retire(1,true);
    old.retire(0,true);
    std::cout<<"resize previous=2 current=1 rejected=3 hits="<<next.renderer.costs().pipelineHits<<'\n';
}
}
