// Read back only in this native contract check. The player consumes the
// same named view inputs on device and never requests classification data.
#include "bridge/compute/Execution.hpp"
#include "gpu/graph/Outputs.hpp"
#include "gpu/graph/Transfers.hpp"
#include "contracts/generated/Gpu.hpp"
#include "runtime/Program.hpp"
#include "../TestFrame.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <span>
#include <vector>
#include <iostream>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::compute;
using U=uint32_t;
using Matrix=glm::mat4;
using Point=glm::vec4;
using Item=std::array<U,2>;
constexpr U count=65;
constexpr size_t viewCount=3;
using Eyes=std::array<Matrix,viewCount>;

Eyes cameras(U time){
    // Binary fractions keep boundary comparisons exact. Nontrivial w and
    // shear distinguish an affine approximation or transposed matrix.
    Eyes eyes{};
    for(U i=0;i<viewCount;++i){
        auto m=Matrix(1.f);
        m[3]={float(int(i)-1)*.75f+float(time)*.125f,.25f,-.0625f,1.f};
        m[0].y=.125f;
        m[2].x=-.25f;
        m[2].w=.125f;
        eyes[i]=m;
    }
    return eyes;
}
std::array<Point,count> cloud(){
    std::array<Point,count> points{};
    for(U i=0;i<count;++i)
        points[i]={float(int(i%13)-6)*.25f,float(int(i%5)-2)*.5f,
                   float(int(i%7)-1)*.25f,0.f};
    return points;
}
std::vector<U> classify(const Eyes& eyes){
    std::vector<U> result;
    for(Point p:cloud()){
        U mask=0;
        for(U i=0;i<viewCount;++i){
            // Compare projected homogeneous coordinates directly. The GPU
            // instead constructs six world planes, then tests each sphere.
            auto q=eyes[i]*Point(glm::vec3(p),1.f);
            if(q.w>0&&std::abs(q.x)<=q.w&&std::abs(q.y)<=q.w&&q.z>=0&&q.z<=q.w)mask|=1u<<i;
        }
        result.push_back(mask);
    }
    return result;
}
Asset isolate(const Asset& original,const std::filesystem::path& source){
    auto plan=original.plan();
    auto& steps=plan.steps;
    std::erase_if(steps,[](const auto& step){
        auto* kernel=std::get_if<wire::ComputeKernel>(&step.value);
        return !(kernel&&kernel->name=="selectViews")&&!std::holds_alternative<wire::SphereVisibility>(step.value);
    });
    ensure(steps.size()==2,"Expected projection and classification");
    const auto& cull=std::get<wire::SphereVisibility>(steps.back().value);
    ensure(cull.count==count&&cull.visible.bytes==count*sizeof(Item),"Wrong control capacity");
    const auto mesh=plan.draws->front().vertices;
    plan.draws->front().indirect.reset();
    plan.readbacks.emplace();
    auto add=[&](const wire::BufferRegion& field){plan.readbacks->push_back({field.resource,field});};
    add(cull.masks);add(cull.visible);add(cull.command);add(cull.status);
    auto points=cloud();
    for(auto& b:plan.buffers){
        if(b.name==mesh.resource||b.name==cull.spheres.resource){
            b.life=wire::BufferLife::Static;
            auto& words=b.words.emplace(b.capacity*b.stride/4,0u);
            if(b.name==cull.spheres.resource){
                ensure(words.size()*sizeof(U)==sizeof(points),"Wrong sphere array shape");
                std::memcpy(words.data(),points.data(),sizeof(points));
            }
        }
    }
    std::erase_if(plan.buffers,[&](const auto& b){
        return b.name!=mesh.resource&&b.name!=cull.spheres.resource&&
               b.name!=cull.planes.resource&&b.name!=cull.masks.resource&&b.name!=cull.visible.resource&&
               b.name!=cull.blocks.resource&&b.name!=cull.command.resource&&b.name!=cull.status.resource;
    });
    return Asset(std::move(plan),source);
}

void check(Execution& exec,const std::vector<U>& masks){
    auto equal=[&](U i,const auto& reference,const char* why){
        auto actual=exec.result(0,i);
        auto expected=std::as_bytes(std::span(reference));
        ensure(actual.size()==expected.size()&&!std::memcmp(actual.data(),expected.data(),actual.size()),why);
    };
    equal(0,masks,"Projection classification disagrees with clip coordinates");
    std::array<Item,count> visible{};
    U n=0;
    for(U i=0;i<count;++i)if(masks[i])visible[n++]={i,masks[i]};
    ensure(n>0&&n<count,"Non-discriminating camera control");
    equal(1,visible,"View mask, source order or unused tail mismatch");
    equal(2,std::array<U,4>{3,n,0,0},"Wrong GPU-generated draw count");
    equal(3,std::array<U,1>{0},"Camera input failed visibility validation");
}

void run(Device& device,const std::filesystem::path& ir){
    Evaluation scene{};
    Program::read(ir).init(scene);
    ensure(scene.graph.compute&&scene.graph.outputs,"Missing scene compute or plans");
    const auto asset=isolate(*scene.graph.compute,ir);
    Execution exec(device,asset,1);
    exec.prepare(device);
    auto routes=*scene.graph.outputs;
    ensure(routes.pipelines.size()==2,"Expected two pipeline declarations");
    outputs::Capabilities caps{{320,180},{4096,4096},16,2,2,2,0,VK_SAMPLE_COUNT_1_BIT,1,{}};
    std::array<Buffer,3> uniforms;
    for(auto& buffer:uniforms)
        buffer=device.buffer(sizeof(contract::gpu::SceneData),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|
                             VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,true);
    test::Frame frame(device);
    auto& g=frame.graph;
    auto pack=[&](const outputs::Plan& plan,const Eyes& eyes){
        std::array<Id,3> ids{};
        for(U i=0;i<plan.batches.size();++i){
            const auto& batch=plan.batches[i];
            contract::gpu::SceneData data{};
            for(U j=0;j<batch.views.size();++j)
                data.eyeVP[j]=eyes[batch.pipeline?2:batch.views[j]];
            uniforms[i].write(&data,sizeof(data));
            ids[i]=gpu::bind(g,"Camera",uniforms[i],Owner::Upload);
        }
        return ids;
    };
    std::vector<U> prior;
    for(U turn=0;turn<6;++turn){
        auto& head=routes.pipelines.front();
        head.grouping=turn%3==0?wire::ViewGrouping::Auto:
                      turn%3==1?wire::ViewGrouping::Strict:wire::ViewGrouping::Disabled;
        if(turn%3==1)head.groups=std::vector<wire::ViewGroup>{{{"right","left"}}};
        else head.groups.reset();
        auto plan=outputs::compile(routes,caps);
        auto inputs=exec.projections(plan);
        ensure(inputs.size()==viewCount,"View binding count changed");
        auto eyes=cameras(turn);
        g.reset();
        auto ids=pack(plan,eyes);
        for(auto& p:inputs)p.matrix.resource=ids.at(p.batch);
        exec.add(g,0,true,nullptr,inputs);
        frame.submit(exec);
        frame.finish(exec,0);
        auto expected=classify(eyes);
        ensure(expected!=prior,"Dynamic projection failed to change mask");
        check(exec,expected);
        prior=std::move(expected);
        g.reset();
        test::rejects([&]{exec.add(g,0,false,nullptr,inputs);},"Reused stale graph view binding");
    }
    auto plan=outputs::compile(routes,caps);
    test::rejects([&]{exec.add(g,0,false);},"Missing current projection bindings");
    auto inactive=plan;
    inactive.foreground=outputs::bit(0);
    test::rejects([&]{(void)exec.projections(inactive);},"Dormant camera accepted as current");
    auto frozen=plan;
    frozen.pipelines[1].schedule.snapshot=wire::SnapshotPolicy::Frozen;
    test::rejects([&]{(void)exec.projections(frozen);},"Frozen camera accepted as current");
    std::cout<<"projection_checks=6 tested_spheres="<<count<<" logical_views="<<viewCount
             <<" grouping=automatic,strict,disabled stale=6\n";
}
} // namespace
int main(int argc,char** argv)try{
    studio::ensure(argc==2,"Expected a projected geometry program");
    studio::Device vk;
    vk.init({},true,UINT32_MAX,14);
    run(vk,argv[1]);
    vk.destroy();
    studio::ensure(!vk.validationErrors&&!vk.validationWarnings,"Vulkan diagnostics during projection");
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
