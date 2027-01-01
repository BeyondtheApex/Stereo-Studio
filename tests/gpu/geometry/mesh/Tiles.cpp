#include "../../trace/Measure.hpp"
#include <array>
#include <cstring>

namespace {
using namespace studio;
using namespace studio::render;
using namespace studio::render::test;
using namespace std::filesystem;
constexpr uint32_t edge=256;
using Words=std::vector<uint32_t>;
template<class F> void reject(F test,const char* name){
    try{test();}catch(const std::exception& e){
        std::cout<<"rejected="<<name<<" reason="<<e.what()<<'\n';
        return;
    }
    throw std::runtime_error(std::string("Expected rejection: ")+name);
}

struct Subject {
    Plan plan;
    Executor render;
    Subject(Device&,PipelineCache& cache,Plan p):plan(std::move(p)),render(cache,plan,2){}
    Receipt record(uint32_t i,bool read){
        return render.execute(i%2,{},{},read?HostCopies::Requested:HostCopies::Omit).value();
    }
    Words words(Receipt receipt,const char* name){
        auto bytes=render.read(receipt,plan.output(name)).value();
        Words result(bytes.size()/4);
        std::memcpy(result.data(),bytes.data(),result.size()*4);
        return result;
    }
    void check(Device& d,bool overflow){
        const std::array slots{record(0,true),record(1,true)};
        for(auto receipt:slots){
            STUDIO_VK(d.wait(receipt.point,10'000'000'000ull));
            ensure(render.ready(receipt),"Mesh submission timed out");
            auto visible=words(receipt,"visible"),image=words(receipt,"result");
            uint32_t n=visible.size()==128?8:64;
            ensure(visible.size()==2*n*n&&image.size()==2*edge*edge,"Tile dimensions");
            uint32_t rows{},covered{};
            const auto step=edge/n;
            Words masks(visible.size()),expected(image.size());
            for(uint32_t i=0;i<n*n;++i){
                if(i%5==0)continue;
                const auto x=i%n,y=i/n;
                masks[rows*2]=i;
                for(uint32_t eye=0;eye<2;++eye){
                    const uint32_t column=x+2*eye-1;
                    if(column>=n)continue;
                    masks[rows*2+1]|=1u<<eye;
                    if(overflow)continue;
                    for(auto b=step/4;b<3*step/4;++b)for(auto a=step/4;a<3*step/4;++a){
                        expected[eye*edge*edge+(step*y+b)*edge+step*column+a]=(i+1)*4+i%3+1;
                        ++covered;
                    }
                }
                ++rows;
            }
            ensure(visible==masks&&words(receipt,"command")==Words{6,rows,0,0,0},"GPU visibility or command mismatch");
            if(image!=expected){
                auto at=std::mismatch(image.begin(),image.end(),expected.begin()).first-image.begin();
                std::cerr<<"pixel="<<at<<" expected="<<expected[at]<<" actual="<<image[at]<<'\n';
                throw std::runtime_error("Stereo coverage, material or object ID mismatch");
            }
            std::cout<<"grid="<<n<<" rows="<<rows<<" eyes=2 covered="<<covered
                     <<" checked="<<expected.size()<<" overflow="<<overflow<<'\n';
        }
        const auto& draw=std::get<wire::RenderDraw>(plan.description().steps.back().value);
        const auto c=render.costs();
        ensure(c.draws==2&&c.guardDispatches==(draw.indirect?(draw.indices?4:2):0),"Unexpected command guards");
    }
};
void limits(Device& d,PipelineCache& cache,const Plan& plan){
    auto& support=*d.meshSupport;
    const auto saved=support;
    auto test=[&](auto& value,const char* name){
        value={};
        reject([&]{Executor e(cache,plan,2);},name);
        support=saved;
    };
    // Reuse a populated cache: an older valid key must never authorize a
    // new launch when device admission fails.
    auto& l=support.limits;
    test(support.enabled.task,"task-disabled");
    test(support.enabled.multiview,"multiview-disabled");
    test(l.maxTaskWorkGroupSize[0],"task-axis");
    test(l.maxTaskWorkGroupInvocations,"task-local");
    test(l.maxTaskWorkGroupCount[0],"task-groups");
    test(l.maxTaskWorkGroupTotalCount,"task-total");
    test(l.maxTaskPayloadSize,"payload");
    test(l.maxTaskPayloadAndSharedMemorySize,"task-memory");
    test(l.maxMeshWorkGroupSize[0],"mesh-axis");
    test(l.maxMeshWorkGroupInvocations,"mesh-local");
    test(l.maxMeshWorkGroupCount[1],"mesh-groups");
    test(l.maxMeshWorkGroupTotalCount,"mesh-total");
    test(l.maxMeshPayloadAndSharedMemorySize,"mesh-memory");
    test(l.maxMeshOutputVertices,"vertices");
    test(l.maxMeshOutputPrimitives,"primitives");
    test(l.maxMeshOutputComponents,"components");
    test(l.maxMeshOutputMemorySize,"outputs");
    test(l.maxMeshPayloadAndOutputMemorySize,"output-payload");
    test(l.maxMeshMultiviewViewCount,"views");
}
}
int main(int argc,char** argv)try{
    ensure(argc>=3,"Expected a renderer plan and mode");
    const auto start=Clock::now();
    auto plan=Plan::load(argv[1]);
    const auto load=elapsed(start);
    const std::string_view mode=argv[2];
    if(mode=="--check")return 0;
    const bool off=mode=="--off",verify=off||mode=="--validate";
    DeviceBootstrap boot;
    auto needs=plan.meshRequirements();
    if(!off)boot.mesh=needs;
    Device d;
    d.init(boot,verify,UINT32_MAX,14);
    const bool enabled=d.meshSupport&&d.meshSupport->enabled.permits(needs);
    ensure(bool(d.meshSupport)==d.graphQueue().meshShader,"Graph mesh availability");
    if(off||!needs.mesh)ensure(!d.meshSupport,"Unexpected mesh feature");
    if(verify){
        PipelineCache cache(d);
        auto root=path(argv[1]).parent_path();
        auto from=[&](const char* name){return Plan::load(root/name);};
        if(!enabled&&needs.mesh){
            reject([&]{Executor e(cache,plan,2);},"mesh-unavailable");
            Subject(d,cache,from("Index8.ir.json")).check(d,false);
        }else{
            Subject(d,cache,plan).check(d,path(argv[1]).filename()=="Overflow8.ir.json");
            if(needs.task)limits(d,cache,plan);
            if(needs.mesh&&!needs.task)reject([&]{Executor e(cache,from("TaskIndirect8.ir.json"),2);},"disabled-task");
        }
    }else if(enabled||!needs.mesh){
        ensure(argc==4&&(mode=="--time"||mode=="--ticks"),"Expected timing mode and frame count");
        measure<Subject>(d,std::move(plan),uint32_t(std::stoul(argv[3])),load,mode=="--ticks");
    }
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Mesh validation diagnostics");
    return enabled||!needs.mesh||off?0:77;
}catch(const std::exception& e){std::cerr<<"Tiles: "<<e.what()<<'\n';return 1;}
