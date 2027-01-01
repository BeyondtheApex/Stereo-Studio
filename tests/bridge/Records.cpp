#include "bridge/Records.hpp"
#include "gpu/Device.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>

namespace {
using namespace studio;
using namespace studio::render;
using Row=std::array<float,4>;
using Rows=std::array<Row,3>;
using Bytes=std::vector<std::byte>;
template<class F> void reject(F f){
    try{f();}catch(const std::exception&){return;}
    throw std::runtime_error("Invalid bridge operation succeeded");
}
template<class T> auto bytes(const T& values){return std::as_bytes(std::span(values));}
void variable(Device& d,const std::filesystem::path& root){
    const auto plan=Plan::load(root/"Variable.ir.json");
    Executor reader(d,plan,2);
    reject([&]{Table bad(d,plan,"transforms",16,2,Tail::Exact,"transforms");});
    Table table(d,plan,"transforms",16,2,Tail::Exact,"length");
    const Rows sample{Row{1,2,3,4},Row{5,6,7,8},Row{9,10,11,12}};
    auto submit=[&](const TableView& page,uint32_t slot){
        return reader.execute(slot,std::array{page.records,page.length.value()}).value();
    };
    auto check=[&](Receipt frame,uint32_t n){
        STUDIO_VK(d.wait(frame.point,10'000'000'000ull));
        ensure(reader.ready(frame),"Unretired variable rows");
        auto rows=reader.read(frame,plan.output("rows")).value();
        auto count=reader.read(frame,plan.output("count")).value();
        Rows expected{};
        std::copy_n(sample.begin(),n,expected.begin());
        ensure(std::ranges::equal(bytes(expected),rows)&&std::ranges::equal(bytes(std::array{n}),count),
            "Wrong table count, contents or tail");
    };
    auto publish=[&](uint64_t seq,uint32_t count){
        return table.write({7,seq},bytes(sample).first(16*count)).value();
    };
    auto first=submit(publish(1,3),0),second=submit(publish(2,1),1);
    ensure(!table.write({7,3},{}),"Dirty pages are still leased");
    check(second,1);
    check(first,3);
    check(submit(publish(3,0),1),0);
    check(submit(publish(4,2),0),2);
    check(submit(publish(5,2),1),2);
    const auto c=table.costs();
    ensure(c.pages==2&&c.busy==1&&c.publications==5&&c.uploadedBytes==160&&c.ranges==8,
        "Variable table lost dirty ranges or uploaded redundant rows");
    reject([&]{table.write({6,55},{});});
    ensure(table.write({8,1},{})->count==0,"New epoch refused");
    std::printf("variable rows=3,1,0,2,2 pages=2 uploads=%llu ranges=%llu blocked=%llu\n",
                c.uploadedBytes,c.ranges,c.busy);
}
void run(Device& d,const std::filesystem::path& root){
    variable(d,root);
    const auto provide=Plan::load(root/"Produce.ir.json"),consume=Plan::load(root/"Consume.ir.json");
    const auto world=root/"World.ir.json";
    Executor generator(d,provide,1),renderer(d,consume,2);
    auto tick=generator.execute(0).value();
    auto screen=generator.publish(tick,provide.output("screen"),consume.input("screen"));
    const auto port=consume.input("transforms");
    auto generated=generator.publish(tick,provide.output("transforms"),port);
    auto submit=[&](const Input& rows,uint32_t slot=0){
        const std::array args{rows,screen};
        return renderer.execute(slot,args).value();
    };
    auto take=[&](Receipt frame){
        STUDIO_VK(d.wait(frame.point,10'000'000'000ull));
        ensure(renderer.ready(frame),"Unretired bridge submission");
        Bytes result;
        for(uint32_t i=0;i<consume.description().outputs.size();++i){
            auto b=renderer.read(frame,i).value();
            result.insert(result.end(),b.begin(),b.end());
        }
        return result;
    };
    auto reference=take(submit(generated));
    ensure(reference.size()==3*32*16*2*4+7*5*4,"Missing reference channels");
    const Rows initial{Row{-12,2,0,0},Row{2,2,.25,1},Row{16,2,.5,2}};
    const Row moved{7,2,.25,1};
    reject([&]{Table bad(d,consume,"transforms",8);});
    Table direct(d,consume,"transforms",16,2);
    auto native=direct.write({1,1},bytes(initial)).value();
    ensure(take(submit(native.records,1))==reference,"Native and GPU input differ");
    auto changed=initial;changed[1]=moved;
    reject([&]{direct.write({1,1},bytes(changed));});
    auto second=direct.write({1,2},bytes(changed)).value();
    ensure(!direct.write({1,3},bytes(initial)),"Two readers did not pin both pages");
    ensure(take(submit(native.records))==reference,"Older page changed");
    auto motion=take(submit(second.records));
    ensure(motion!=reference,"A changed transform had no effect");
    native={};second={};
    ensure(direct.write({1,3},bytes(initial))->count==3,"Failed to resume after retirement");
    reject([&]{direct.write({1,2},bytes(initial));});
    reject([&]{direct.write({2,1},bytes(moved));});

    runtime::Host host;
    host.load(world);
    auto key=host.entity("pieces","near");
    auto far=host.entity("pieces","far");
    reject([&]{host.column("transforms","wrong",16,3);});
    bridge::Records ecs(d,consume,"transforms",host,"transforms","translation-id",16,1);
    auto column=ecs.column();
    auto v=host.step();
    ensure(v.version.sequence==1&&v.seconds==1./120&&host.owners(column).size()==3,"Wrong logic sample");
    auto prior=submit(ecs.sample(host).value().records);
    ensure(ecs.sample(host)->count==3,"Identical publication unavailable to second reader");
    host.put(column,key,bytes(moved));
    ensure(!ecs.sample(host),"In-flight instance overwritten");
    ensure(take(prior)==reference,"ECS and GPU reference differ");
    ensure(take(submit(ecs.sample(host)->records))==motion,"One-row update differs");
    auto cost=ecs.costs();
    ensure(cost.uploadedBytes==64&&cost.ranges==2&&cost.pages==1&&cost.busy==1&&cost.hits==1,"Expected 48 initial and 16 changed bytes");
    host.put(column,key,bytes(moved));
    ensure(ecs.sample(host)->count==3&&ecs.costs().uploadedBytes==64,"Unchanged row reuploaded");
    ensure(host.alive(far)&&host.destroy(far)&&!host.alive(far)&&!host.destroy(far),"Old handle survived deletion");
    reject([&]{host.put(column,far,bytes(initial[2]));});
    auto reduced=ecs.sample(host).value();
    ensure(reduced.count==2&&take(submit(reduced.records))!=motion,"Removed instance still visible");
    auto fresh=host.create("pieces","far");
    ensure(fresh.key!=far.key,"Recycled slot retained stale generation");
    host.put(column,fresh,bytes(initial[2]));
    ensure(!ecs.sample(host),"New generation overwrote a live page");
    reduced={};
    ensure(take(submit(ecs.sample(host)->records))==motion,"New slot contaminated by prior generation");
    ensure(host.remove(column,key)&&host.owners(column)[1].key==fresh.key,"Dense owner move failed");
    host.put(column,key,bytes(initial[1]));
    ensure(take(submit(ecs.sample(host)->records))==reference,"Order changed rendered identities");
    auto frozen=ecs.sample(host).value();
    for(const auto* file:{"owner","capacity","duplicate","width","tooMany","invalidName","invalidColumn","nestedName","negative","float","array","unknown","sameKey"}){
        reject([&]{host.load(root/(std::string(file)+".json"));});
        ensure(host.records(column).rows.count==3,"Failed load damaged the old world");
    }
    host.load(world);
    reject([&]{ecs.sample(host);});
    reject([&]{host.put(column,key,bytes(initial[1]));});
    host.close();
    ensure(take(submit(frozen.records))==reference,"Reload or close invalidated frozen input");
    auto producer=generated.producer;
    resources::Version source{producer.origin,producer.generation,producer.version};
    auto imported=bridge::deviceInput(port,generated.view,producer,source,generated.lease,Select::Submitted);
    ensure(take(submit(imported))==reference,"Compatible device stream was copied or changed");
    ++source.generation;
    reject([&]{bridge::deviceInput(port,generated.view,producer,source,generated.lease);});
    auto work=renderer.costs();
    ensure(work.resources.uploadBytes==120&&!work.resources.copiedBytes&&work.dispatches==work.submissions&&
        work.draws==3*work.submissions,"Bridge introduced extra graphics work");
    std::printf("bridge input=GPU+native+ECS outputs=4 views=2 reference=%zu initial=48 changed=16 pages=%u busy=%llu submissions=%llu\n",
        reference.size(),cost.pages,ecs.costs().busy,work.submissions);
}
}
int main(int argc,char** argv)try{
    studio::ensure(argc==2,"Expected program directory");
    studio::Device device;
    device.init({},true,UINT32_MAX,14);
    run(device,argv[1]);
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Bridge validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Bridge failed: %s\n",e.what());
    return 1;
}
