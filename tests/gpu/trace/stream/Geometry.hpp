#pragma once
#include "Streaming.hpp"
#include "standard/Acceleration.hpp"

namespace stream {
const Words& initial(const Plan& plan,std::string_view name){
    for(auto& r:plan.description().resources)if(r.name==name&&r.initial)return *r.initial;
    throw std::runtime_error("Absent standard material stream");
}
struct Geometry {
    Batch lane;
    Resources pool;
    Resources::Index positions;
    std::array<std::unique_ptr<RayScene>,slots> scenes;
    std::array<Input,slots> supplied{};
    Words vertices;
    uint32_t port,world;
    bool fixed,refit,moving;
    uint64_t builds{},updates{},hits{},storage{},scratch{};
    Geometry(Device& d,Queue owner,const Plan& plan,bool timing,std::string_view route)
        :lane(d,owner,timing),pool(d,slots,owner),vertices(initial(plan,"rest")),
         port(plan.input("positions")),world(plan.accelerationInput("world")),
         fixed(route=="keep"),refit(route=="update"),moving(route=="moving"||refit){
        ensure(vertices.size()==6*16,"Wrong standard vertex ABI");
        positions=pool.buffer(vertices.size()*4,bufferUsage(Use::CopyDst)|bufferUsage(Use::StorageRead)|
                              bufferUsage(Use::BuildInput));
        pool.allowPublication(positions);
        const auto& rows=initial(plan,"stage.instances");
        auto instances=standard::rayInstances(rows,[](const standard::Instance& row){
            ensure(row.object<=64*36&&row.material==(row.object-1)%pages,"Wrong scheduled instance");
            return 255;
        });
        ensure(instances.size()==64*36,"Wrong standard instance count");
        for(auto& scene:scenes){
            scene=std::make_unique<RayScene>(d,pool,6,64,instances,
                refit?RayGeometry::Deforming:RayGeometry::Fixed);
            storage+=scene->storageBytes();
            scratch+=scene->scratchBytes();
        }
    }
    uint32_t z(uint32_t frame)const{return 8+(moving?frame%4:0);}
    void produce(uint32_t frame){
        const uint32_t slot=frame%slots;
        auto& scene=*scenes[slot];
        auto& input=supplied[slot];
        if(fixed&&input.lease){++hits;return;}
        ensure(!scene.busy(),"Replacing a hierarchy held by a GPU reader");
        input={};
        lane.begin(slot);
        auto& graph=lane.graph;
        pool.begin(graph,slot);
        auto mesh=pool.bind(positions);
        for(size_t i=2;i<vertices.size();i+=16)vertices[i]=std::bit_cast<uint32_t>(float(z(frame)-8)/16.f);
        pool.upload(mesh,std::as_bytes(std::span(vertices)));
        if(refit&&scene.publication().version){
            scene.update(graph,{mesh,Use::BuildInput});
            ++updates;
        }else{
            scene.build(graph,{mesh,Use::BuildInput});
            ++builds;
        }
        const auto view=graph.resolve({mesh,Use::StorageRead});
        const auto point=lane.submit(slot);
        pool.submitted(point);
        const Producer data{graph.queue(),{VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT},
                            point.value,view.identity,slot+1,point};
        input={port,view,data,pool.retainOutput(positions,slot),{},wire::RenderSemantic::Data,Select::Submitted};
    }
    double retire(uint32_t slot){
        if(!lane.commands.pending(slot))return 0;
        ensure(pool.retire(slot),"Reader completed before geometry was ready");
        return lane.retire(slot);
    }
    AccelerationInput snapshot(uint32_t slot)const{
        auto v=scenes[slot]->view();
        ensure(v.publication().ready==supplied[slot].producer.ready,"Mixed raster and ray generations");
        return {world,std::move(v)};
    }
};
}
