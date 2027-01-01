#include "host/bindings/File.hpp"
#include "renderer/Table.hpp"
#include "runtime/Player.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>

using namespace studio;
namespace {
void check(bool result,const char* error){
    if(!result)throw std::runtime_error(error);
}

// The player owns just the actor plan. The embedder provides two unlinked
// ports and delegates all actor streams to the normal file publisher.
class External final:public host::RenderSources {
    std::unique_ptr<host::RenderSources> actors;
    render::Plan consumer;
    std::optional<render::Plan> producer;
    std::optional<render::Executor> executor;
    std::optional<render::Table> tint,poses;
    std::vector<render::HostValue> values;
    std::optional<render::Input> held;
    uint64_t samples{},blocked{};
    const bool changed;
public:
    External(const render::Session::Prepared& program,const host::SourceSchedule& timing,
             std::string_view mode,std::string_view controls):
        actors(host::bindings::prepare(program,timing,"device.bindings.json",nullptr)),
        consumer(program.plan(0)),changed(controls=="DeviceInputs"){
        check(program.units().size()==1&&program.units()[0]=="actors"&&!actors->usesPhysics&&actors->scenes.empty(),
              "Unexpected consumer");
        check(changed||controls=="DeviceStart","Unknown controls");
        inputs=actors->inputs;
        dependencies=actors->dependencies;
        inputs.push_back("actors/tint");
        if(mode!="missing")inputs.push_back("actors/poses");
        values.resize(inputs.size());
        if(mode=="device"){
            dependencies.emplace_back(std::string(controls)+".ir.json");
            auto supplied=render::Session::prepare(dependencies.back());
            check(supplied.units().size()==2&&supplied.units()[0]=="device"&&
                  supplied.plan(1).description()==consumer.description(),"Changed consumer");
            producer=supplied.plan(0);
        }else check(mode=="mapped"||mode=="missing","Unknown producer");
    }
    void activate(Device& device)override{
        actors->activate(device);
        if(producer)executor.emplace(device,*producer,2);
        else{
            tint.emplace(device,consumer,"tint",16);
            poses.emplace(device,consumer,"poses",4);
        }
    }
    void reconnect(const render::Connections& c)override{
        actors->reconnect(c);
        for(size_t i=0;i<inputs.size();++i)values[i].source=c.source(inputs[i]);
    }
    host::Publications sample(const render::Sample& time,const StereoView* eyes)override{
        check(time.sequence==++samples,"Repeated sample");
        auto cast=actors->sample(time,eyes);
        check(cast.inputs.size()+2==values.size()&&cast.acceleration.empty(),"Unexpected actor inputs");
        std::ranges::copy(cast.inputs,values.begin());
        auto& color=values[cast.inputs.size()].input;
        auto& pose=values.back().input;
        if(executor){
            auto slot=uint32_t((samples-1)%2);
            if(samples==3){
                // The player has retired frame 1. A separate reader of just
                // its colors still prevents either buffer being overwritten.
                check(held&&slot==0&&!executor->execute(slot)&&executor->costs().submissions==2,
                      "Overwrote a borrowed device output");
                held.reset();
                ++blocked;
            }
            auto receipt=executor->execute(slot).value();
            color=executor->publish(receipt,producer->output("colors"),consumer.input("tint"));
            pose=executor->publish(receipt,producer->output("transforms"),consumer.input("poses"));
            check(color.producer.ready.value==receipt.point.value&&pose.producer.ready.value==receipt.point.value&&
                  color.lease&&pose.lease&&color.select==render::Select::Submitted&&pose.select==color.select,
                  "Lost producer lease or point");
            if(samples==1)held=color;
        }else{
            std::array<float,12> colors{1,1,1,1,1,1,1,1,changed?.2f:0,changed?.1f:0,1,1};
            std::array<float,28> hand{0,0,0,1,changed?-.4f:0,changed?1.18f:0,changed?.23f:0};
            color=tint->write({time.epoch,1},std::as_bytes(std::span(colors))).value().records;
            pose=poses->write({time.epoch,1},std::as_bytes(std::span(hand))).value().records;
        }
        return {values};
    }
    void report(std::ostream& os)const override{
        actors->report(os);
        os<<" external_samples="<<samples<<" external_busy="<<blocked;
        if(executor){
            auto c=executor->costs();
            os<<" external_submissions="<<c.submissions<<" external_dispatches="<<c.dispatches
              <<" external_copies="<<c.resources.copiedBytes<<" external_reads="<<c.resources.readbackBytes
              <<" external_bytes="<<c.resources.uploadBytes<<" external_peak="<<c.resources.peakBytes;
        }else{
            auto a=tint->costs(),b=poses->costs();
            os<<" external_publications="<<a.publications+b.publications<<" external_hits="<<a.hits+b.hits
              <<" external_bytes="<<a.uploadedBytes+b.uploadedBytes;
        }
    }
};

struct Binding final:host::RenderBinding {
    std::string_view mode,controls;
    Binding(std::string_view kind,std::string_view state):mode(kind),controls(state){}
    std::unique_ptr<host::RenderSources> prepare(const render::Session::Prepared& program,
                                                 const host::SourceSchedule& timing)const override{
        return std::make_unique<External>(program,timing,mode,controls);
    }
};
}

int main(int argc,char** argv)try{
    check(argc>3,"Expected a producer, controls and player flags");
    Binding binding(argv[1],argv[2]);
    PlayerHost host{.visible=false,.rendererSources=&binding};
    argv[2]=argv[0];argv+=2;argc-=2;
    checkLaunch(argc,argv,host);
    return run(argc,argv,host);
}catch(const std::exception& error){
    std::cerr<<"external actor feed: "<<error.what()<<'\n';
    return 1;
}
