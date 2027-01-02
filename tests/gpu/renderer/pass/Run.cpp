#include "renderer/Plan.hpp"
#include "gpu/Device.hpp"
#include "core/Digest.hpp"
#include <cstdio>
#include <cstring>
#include <filesystem>

void lifecycle(studio::Device&,const std::filesystem::path&);
void namedPasses(studio::Device&,const std::filesystem::path&);
void queueClocks(studio::Device&,const std::filesystem::path&);
namespace {
using namespace studio;
using namespace studio::render;
void sample(Device& d,const Plan& plan){
    Executor player(d,plan);
    auto receipt=player.execute(0).value();
    STUDIO_VK(d.wait(receipt.point,10'000'000'000ull));
    ensure(player.ready(receipt),"GPU timeout");
    for(uint32_t i=0;i<plan.description().outputs.size();++i){
        auto data=player.read(receipt,i);
        if(!data)continue;
        std::printf("output %u %zu %s",i,data->size(),assets::hexDigest(*data).c_str());
        if(data->size()==16){
            uint32_t v[4];std::memcpy(v,data->data(),16);
            for(auto j:v)std::printf(" %u",j);
        }
        std::puts("");
    }
    auto c=player.costs();
    auto& a=c.extensions;
    std::printf("vulkanSubmissions=%llu externalSubmissions=%llu queueWaits=%llu sharedBytes=%llu sharedHandles=%llu "
                "ownership=%llu recoveries=%llu\n",c.submissions+a.hostPrefixes+a.recoverySubmissions,a.queueSubmissions,
                a.gpuWaits,a.importedBytes,a.importedHandles,a.ownershipBarriers,a.recoverySubmissions);
    std::printf("libraries=%llu instances=%llu calls=%llu submitted=%llu resets=%llu draws=%llu dispatches=%llu "
                "passDispatches=%llu passCopies=%llu submissions=%llu uploads=%llu readback=%llu copies=%llu images=%u buffers=%u loadNs=%llu createNs=%llu\n",
                a.libraries,a.instances,a.calls,a.submitted,a.resets,c.draws,c.dispatches,a.dispatches,a.copyBytes,c.submissions,
                c.resources.uploadBytes,c.resources.readbackBytes,c.resources.copiedBytes,c.graph.imageBarriers,
                c.graph.bufferBarriers,a.loadNs,a.createNs);
}
}
int main(int argc,char** argv)try{
    ensure(argc>=2,"Expected a plan");
    if(argc==3&&std::string_view(argv[1])=="--check"){
        auto plan=Plan::load(argv[2]);
        std::printf("Validated %u steps\n",plan.workCount());
        return 0;
    }
    const bool series=std::filesystem::is_directory(argv[1]);
    const bool validation=argc>2&&std::string_view(argv[2])=="--validate";
    Device device;
    device.init({},validation,UINT32_MAX,14);
    std::printf("device=%s driver=%u api=%u validation=%u\n",device.props.deviceName,
                device.props.driverVersion,device.props.apiVersion,uint32_t(validation));
    try{
        if(argc==4&&std::string_view(argv[3])=="--queue-clock")queueClocks(device,argv[1]);
        else if(argc==4&&std::string_view(argv[3])=="--named")namedPasses(device,argv[1]);
        else if(series)lifecycle(device,argv[1]);
        else sample(device,Plan::load(argv[1]));
    }catch(...){device.destroy();throw;}
    device.destroy();
    ensure(!device.validationErrors&&!device.validationWarnings,"Renderer validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Pass: %s\n",e.what());return 1;
}
