#include "host/RenderSources.hpp"
#include "renderer/Table.hpp"
#include "runtime/Player.hpp"
#include "runtime/Views.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace studio;
namespace {
void check(bool ok,const char* label){if(!ok)throw std::runtime_error(label);}
struct Feed final:host::RenderSources {
    render::Plan plan;
    host::SourceSchedule timing;
    std::optional<render::Table> rows;
    std::array<render::HostValue,1> values{};
    uint64_t samples{},installed{};
    int64_t predicted{};
    Feed(const render::Plan& p,host::SourceSchedule schedule,std::string_view mode):plan(p),timing(schedule){
        check(plan.description().resources.at(plan.input("observations")).width==48,"observations shape");
        if(mode!="missing")inputs.push_back(mode=="typo"?"camera/observation":"camera/observations");
        if(mode=="duplicate")inputs.push_back("camera/observations");
        if(mode=="extra")scenes.push_back({"camera","unknown"});
    }
    void activate(Device& d)override{
        check(!rows,"duplicate activation");
        rows.emplace(d,plan,"observations",16);
        std::cout<<"activated observation feed\n";
    }
    void reconnect(const render::Connections& s)override{
        check(rows&&installed!=s.installation(),"reconnect");
        installed=s.installation();
        values.front().source=s.source("camera/observations");
    }
    host::Publications sample(const render::Sample& t,const StereoView* eyes)override{
        check(t.sequence==++samples&&std::abs(t.seconds-(timing.startSeconds+double(samples-1)/timing.displayHz))<1e-10,
              "wrong sample time");
        check(timing.xr==bool(eyes)&&(eyes?t.predictedNs>predicted:t.predictedNs==0),"wrong XR stamp");
        predicted=t.predictedNs;
        using Row=std::array<float,4>;
        std::array<Row,3> sample={Row{-.5f,-5,0,0},Row{.5f,5,0,0},Row{.5f,-5,0,float(samples%2)}};
        if(eyes)for(unsigned i=0;i<2;++i){
            const auto& e=eyes->eye[i];
            sample[i]={e.x,e.y,e.z,.1f};
        }
        values.front().input=rows->write({t.epoch,t.sequence},std::as_bytes(std::span(sample))).value().records;
        return {values};
    }
};
struct Factory final:host::RenderBinding {
    std::string_view mode;
    mutable int checks{};
    explicit Factory(std::string_view arg):mode(arg){}
    std::unique_ptr<host::RenderSources> prepare(const render::Session::Prepared& p,
                                                 const host::SourceSchedule& timing)const override{
        ++checks;
        if(mode=="none")return {};
        auto unit=std::ranges::find(p.units(),"camera");
        check(unit!=p.units().end(),"no camera unit");
        return std::make_unique<Feed>(p.plan(uint32_t(unit-p.units().begin())),timing,mode);
    }
};
}

int main(int argc,char** argv)try{
    check(argc>2,"expected mode and player flags");
    Factory factory(argv[1]);
    PlayerHost host{.visible=false,.rendererSources=&factory};
    argv[1]=argv[0];++argv;--argc;
    checkLaunch(argc,argv,host);
    check(factory.checks==1,"missing cold check");
    const auto result=run(argc,argv,host);
    check(factory.checks==2,"missing cold activation");
    return result;
}catch(const std::exception& error){
    std::cerr<<"native player: "<<error.what()<<'\n';return 1;
}
