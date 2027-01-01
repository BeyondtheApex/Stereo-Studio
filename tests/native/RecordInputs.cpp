#include "bridge/RecordInputs.hpp"
#include "../gpu/TestFrame.hpp"
#include <array>
#include <cstring>
#include <iostream>

namespace {
using namespace studio;
using namespace studio::gpu;
using test::rejects;

void records(Device& device){
    Publications catalog;
    bridge::RecordInputs inputs;
    const resources::RecordSource table[]={
        {"opaque","bytes",3,4096}, {"sensor.data","xyz.pad",16,2},
        {"idle","unrequested",4,50000},{"sensor.id","id",4,1}
    };
    inputs.install(catalog,table);
    bool installed=false;
    try{inputs.install(catalog,table);}catch(const std::logic_error&){installed=true;}
    ensure(installed,"Replaced a live catalog");
    rejects([&]{catalog.resolve("opaque","bytes");},"Read a CPU-only channel");
    rejects([&]{catalog.resolve("sensor.id","xyz.pad");},"Resolved a mismatched format");
    const auto a=catalog.resolve("sensor.data","xyz.pad");
    const auto b=catalog.resolve("sensor.id","id");
    const auto c=catalog.declare("strict","abc",16);
    const std::array ports{b,a,b};
    auto pages=inputs.compile(device,ports,2);
    ensure(pages.reserved==72&&pages.requested==std::vector<uint32_t>{1,3},"Unused or duplicate input allocated");
    Graph g(device.graphQueue());
    std::array<resources::RecordView,2> rows{{
        {1,{21,3,0},{0,16,0},{},0},
        {3,{21,3,0},{0,4,0},{},0}
    }};
    resources::Records packet{21,3,9,rows};
    ensure(pages.upload(0,9,packet)==0,"Unpublished data consumed upload space");
    pages.publish(g,catalog,0);
    const auto empty=catalog.read(g,a);
    ensure(!empty.version&&!empty.rows.count,"Fabricated a published row");
    rejects([&]{catalog.publish(g,c,empty);},"An ordinary source accepted version zero");
    g.reset();
    std::array data{7u,11u,9u,8u,4u,3u,2u,1u};
    rows[0] = {1,{21,3,1},{0,16,2},std::as_bytes(std::span(data)),4000};
    rows[1] = {3,{21,3,1},{0,4,1},std::as_bytes(std::span(data).first(1)),4000};
    rejects([&]{pages.upload(0,10,packet);},"Stale display accepted");
    rejects([&]{pages.upload(2,9,packet);},"Nonexistent slot accepted");
    for(int trial=0;trial<7;++trial){
        auto& v=rows.back();
        const auto good=v;
        switch(trial){
        case 0:++v.source;break;
        case 1:++v.version.world;break;
        case 2:++v.version.generation;break;
        case 3:v.rows.count=2;break;
        case 4:v.data=v.data.first(3);break;
        case 5:v.timestampNs=-1;break;
        case 6:v.version.sequence=0;break;
        }
        rejects([&]{pages.upload(0,9,packet);},"Malformed row advanced a slot");
        v=good;
    }
    ensure(pages.upload(0,9,packet)==36&&pages.upload(0,9,packet)==0&&pages.upload(1,9,packet)==36,
           "Partial slot mutation or incorrect version reuse");
    pages.publish(g,catalog,0);
    const auto first=g.resource(catalog.read(g,a).id).buffer.handle;
    const auto original=data[0];
    data[0]=50;
    ensure(!std::memcmp(pages.pages[0].buffer.mapped,&original,4),"Retained producer pointer");
    ++rows[0].version.sequence;
    ensure(pages.upload(1,9,packet)==32,"Rewrote an unchanged channel");
    g.reset();pages.publish(g,catalog,1);
    ensure(first!=g.resource(catalog.read(g,a).id).buffer.handle&&catalog.read(g,a).version==rows[0].version,
           "Frame slots alias or lost their publication identity");
    --rows[0].version.sequence;
    rejects([&]{pages.upload(1,9,packet);},"Old sequence accepted");
    rows[0]={1,{21,3,3},{0,16,0},{},5000};
    ensure(pages.upload(1,9,packet)==4&&!pages.upload(1,9,packet),"Clear did not scrub the visible word once");
    g.reset();pages.publish(g,catalog,1);
    ensure(catalog.read(g,a).version.sequence==3&&!catalog.read(g,a).rows.count,"Missing explicit clear");
    std::cout<<"Verified sparse selection, shared reads, zero row, slot reuse, atomic rejection and clear\n";
}
}
int main()try{
    studio::Device device;
    device.init({},true,UINT32_MAX,14);
    records(device);
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Record input diagnostics");
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
