#include "gpu/Device.hpp"
#include "TableSamples.hpp"
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

namespace {
using namespace studio;
using namespace studio::render;
using std::filesystem::path;
using namespace studio::tables;
void scalar(Device& d,const Plan& direct,const Plan& table,Images& expected){
    ensure(!d.sampledImageIndexing&&!direct.requiresSampledImageIndexing()&&table.requiresSampledImageIndexing(),
        "Unexpected indexing capability or dead table requirement");
    reject([&]{Executor e(d,table,1);},"sampled image indexing");
    Executor e(d,direct,2);
    expected=read(d,e,e.execute(0).value(),direct);
    ensure(expected.size()==11&&expected==read(d,e,e.execute(1).value(),direct),"Scalar reference changed");
    auto c=e.costs();
    std::printf("Scalar outputs=%zu draws=%llu builds=%llu hits=%llu descriptors=%llu\n",
        expected.size(),c.draws,c.pipelineBuilds,c.pipelineHits,c.descriptorWrites);
}
void limits(Device& d,const Plan& plan){
    auto& caps=d.props.limits;
    const auto saved=caps;
    // Vertex and fragment each bind a distinct uniform and share one
    // storage buffer. The fragment also binds a second storage buffer.
    caps.maxPerStageDescriptorUniformBuffers=1;
    caps.maxDescriptorSetUniformBuffers=2;
    caps.maxDescriptorSetStorageBuffers=2;
    caps.maxDescriptorSetStorageImages=1;
    caps.maxDescriptorSetSamplers=1;
    // Fragment has one color, two storage buffers, a uniform, and an image.
    // The standalone sampler counts for neither aggregate resource limit.
    caps.maxPerStageResources=5;
    caps.maxFragmentCombinedOutputResources=3;
    caps.maxFragmentOutputAttachments=1;
    auto before=d.submittedPoint().value;
    auto reduce=[&](uint32_t& cap,std::string_view diagnostic){
        --cap;
        reject([&]{Executor invalid(d,plan,1);},diagnostic);
        ++cap;
        ensure(d.submittedPoint().value==before,"Device limit rejection submitted work");
    };
    reduce(caps.maxDescriptorSetUniformBuffers,"Uniform buffer descriptor set limit");
    reduce(caps.maxDescriptorSetStorageBuffers,"Storage buffer descriptor set limit");
    reduce(caps.maxDescriptorSetStorageImages,"Storage image descriptor set limit");
    reduce(caps.maxDescriptorSetSamplers,"Sampler descriptor set limit");
    reduce(caps.maxPerStageResources,"Per-stage descriptor limit");
    reduce(caps.maxFragmentCombinedOutputResources,"Fragment combined output resource limit");
    reduce(caps.maxFragmentOutputAttachments,"Fragment output attachment limit");
    Executor exact(d,plan,1);
    auto pixels=read(d,exact,exact.execute(0).value(),plan);
    ensure(pixels==Images{{std::byte{255},std::byte{},std::byte{255},std::byte{255}}},
           "Exact set limits rejected a shared descriptor");
    caps=saved;
    std::printf("Set limits rejected=4 fragmentRejected=3 exact=1 shared=1\n");
}
void indexed(Device& d,const path& folder,const Plan& plan,const Plan& direct,const Images& expected,uint32_t size){
    auto& limits=d.props.limits;
    const auto available=limits.maxPerStageDescriptorSampledImages;
    // The lit variant binds three additional images, four storage buffers
    // and five color outputs. Trim exactly one entry from each budget.
    const auto sampled=size+3,resources=sampled+4+5;
    if(available<sampled||limits.maxDescriptorSetSampledImages<sampled||limits.maxPerStageResources<resources){
        reject([&]{Executor invalid(d,plan,1);},"descriptor");
        std::printf("Table %u requires more descriptors than this device provides\n",size);
        return;
    }
    // Simulate each smaller budget independently, then execute the direct
    // plan on that device without lifting the cap or replacing the driver.
    auto fallback=[&](uint32_t& cap,uint32_t required,std::string_view diagnostic){
        const auto original=cap;
        cap=required-1;
        auto before=d.submittedPoint().value;
        reject([&]{Executor invalid(d,plan,1);},diagnostic);
        ensure(d.submittedPoint().value==before,"Rejected table submitted work");
        Executor plain(d,direct,1);
        ensure(read(d,plain,plain.execute(0).value(),direct)==expected,"Device fallback changed outputs");
        cap=original;
    };
    fallback(limits.maxPerStageDescriptorSampledImages,sampled,"Per-stage descriptor limit");
    fallback(limits.maxDescriptorSetSampledImages,sampled,"Sampled image descriptor set limit");
    fallback(limits.maxPerStageResources,resources,"Per-stage descriptor limit");
    std::printf("Table size=%u fallback=3 identical=%zu\n",size,expected.size());
    PipelineCache cache(d);
    Executor current(cache,plan,2);
    auto a=current.execute(0).value();
    const auto changed=Plan::load(folder/("Swap"+std::to_string(size)+".ir.json"));
    Executor replacement(cache,changed,2);
    ensure(!replacement.costs().pipelineBuilds&&replacement.costs().pipelineHits==plan.workCount(),
        "Changing image views changed the pipeline key");
    auto b=replacement.execute(0).value();
    cache.clear();
    const auto swapped=read(d,replacement,b,changed);
    auto reordered=expected;
    // Slots zero and two are both linear unlit surfaces. A reload that
    // exchanges these two textures must change only the corresponding RGB.
    for(size_t i=0;i<reordered.size();++i)if(changed.description().outputs[i].name.ends_with(".color")){
        auto& image=reordered[i];
        for(int eye=0;eye<2;++eye)for(int y=2;y<8;++y)for(int x=2+2*eye;x<10+2*eye;++x){
            size_t a=((eye*48+y)*80+x)*8;
            for(int channel=0;channel<6;++channel)std::swap(image[a+channel],image[a+160+channel]);
        }
    }
    ensure(swapped.front()!=expected.front()&&swapped==reordered,"Reload changed unexpected texture bindings");
    ensure(read(d,current,a,plan)==expected,"Reload invalidated old descriptors");
    auto c=current.costs();
    for(int i=0;i<3;++i)ensure(read(d,current,current.execute(0).value(),plan)==expected,
        "Indexed and scalar attachments differ");
    ensure(current.costs().descriptorWrites==c.descriptorWrites,"Rewrote a static array");
    ensure(current.costs().resources.uploadBytes==c.resources.uploadBytes,"Reuploaded static textures");
    std::printf("Table size=%u passes=%u builds=%llu hits=%llu descriptors=%llu reloadHits=%llu\n",
        size,plan.workCount(),c.pipelineBuilds,c.pipelineHits,c.descriptorWrites,replacement.costs().pipelineHits);
}
void run(const path& folder){
    const auto direct=Plan::load(folder/"Direct.ir.json"),small=Plan::load(folder/"Small.ir.json"),
        wide=Plan::load(folder/"Wide.ir.json");
    ensure(direct.workCount()>small.workCount()&&small.workCount()>wide.workCount(),"Missing page batching");
    Images expected;
    Device fallback;
    fallback.init({},true,UINT32_MAX,14);
    limits(fallback,Plan::load(folder/"Limits.ir.json"));
    scalar(fallback,direct,small,expected);
    fallback.destroy();
    ensure(!fallback.validationErrors&&!fallback.validationWarnings,"Scalar device validation diagnostics");
    Device d;
    DeviceBootstrap boot;
    boot.sampledImageIndexing=true;
    d.init(boot,true,UINT32_MAX,14);
    const auto& l=d.props.limits;
    std::printf("Image tables enabled=%d stage=%u set=%u resources=%u\n",d.sampledImageIndexing,
        l.maxPerStageDescriptorSampledImages,l.maxDescriptorSetSampledImages,l.maxPerStageResources);
    if(d.sampledImageIndexing){
        indexed(d,folder,small,direct,expected,16);
        indexed(d,folder,wide,direct,expected,256);
    }else reject([&]{Executor e(d,small);},"sampled image indexing");
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Table device validation diagnostics");
}
}
int main(int argc,char** argv)try{
    ensure(argc==2,"Expected a directory of table plans");
    run(argv[1]);
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Image tables. %s\n",e.what());return 1;
}
