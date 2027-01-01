// A two-color sentinel makes per-layer routing, cropped coverage and aliasing
// independently observable, including when the presenting adapter is absent.
#include "gpu/graph/OutputRoutes.hpp"
#include "gpu/graph/OutputDevice.hpp"
#include "gpu/graph/Transfers.hpp"
#include "compute/Timer.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <string_view>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::outputs;
using namespace studio::wire;
constexpr VkExtent2D extent{32,20};
constexpr auto fmt=VK_FORMAT_R8G8B8A8_UNORM;
constexpr auto usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
constexpr uint32_t projections[]{0,1};

OutputPlan input(){
    OutputPlan description{.version=OutputPlanVersion};
    auto& source=description.pipelines.emplace_back();
    source.name="pair";source.grouping=ViewGrouping::Strict;
    source.views={{"left",ViewSource::XR,0},{"right",ViewSource::XR,1}};
    source.groups=std::vector<ViewGroup>{{{"right","left"}}};
    source.outputs={{"image",ImageStage::Display}};
    description.targets={
        {.name="projection",.kind=TargetKind::XR,.format=TargetFormat::Negotiated,.color=TargetColor::Display,.layers=2},
        {.name="physical",.kind=TargetKind::Offscreen,.format=TargetFormat::Rgba8Unorm,.color=TargetColor::Display,.layers=2},
        {.name="preview",.kind=TargetKind::Offscreen,.format=TargetFormat::Rgba8Unorm,.color=TargetColor::Display,.layers=1}};
    for(uint32_t i=0;i<2;++i){
        const auto& name=source.views[i].name;
        OutputBinding b{.pipeline=source.name,.output="image",.view=name,.target="projection",.targetLayer=i,
                        .conversion=ImageConversion::Identity};
        description.bindings.push_back(b);
        b.target="physical";b.targetLayer=1-i;
        description.bindings.push_back(b);
        b.target="preview";b.targetLayer=0;b.conversion=ImageConversion::Scale;
        b.sourceRegion=PixelRegion{4,1,22,16};
        b.targetRegion=PixelRegion{2+i*15,2,13,16};
        description.bindings.push_back(b);
    }
    return description;
}

void attachments(Device& device){
    auto src=device.arrayImage(extent,fmt,usage,1);
    src.prepareSlices();
    ensure(src.slice(0)==src.view,"Unnecessary dedicated view for one layer");
    auto external=device.arrayImage(extent,fmt,usage,3);
    external.prepareSlices();
    const auto first=external.slice(0);
    external.prepareSlices();
    ensure(first==external.slice(0)&&first!=external.slice(1)&&first!=external.slice(2),
           "Projection layer handles are not distinct and stable");
    src=std::move(external);
    ensure(external.slices.empty()&&src.slice(0)==first,"Slice ownership lost during move");
    bool failed=false;
    try{src.slice(3);}catch(const std::runtime_error&){failed=true;}
    ensure(failed,"Out-of-range layer acquired");
}

void declaredOrder(Device& device){
    Graph graph({device.dev,device.queue,device.family});
    for(unsigned pass=0;pass<2;++pass){
        graph.reset();
        unsigned seen=0;
        graph.cut("First observer",[&](VkCommandBuffer cmd){
            ensure(cmd&&seen++==0,"Observer sequence was not preserved");
            bool rejected=false;
            try{graph.reset();}catch(const std::invalid_argument&){rejected=true;}
            ensure(rejected,"Reentrant recording reset");
        });
        graph.cut("Last observer",[&](VkCommandBuffer){ensure(seen++==1,"Observer sequence was not preserved");});
        device.immediate([&](VkCommandBuffer cmd){
            graph.record(cmd);
            bool rejected=false;
            try{graph.record(cmd);}catch(const std::invalid_argument&){rejected=true;}
            ensure(rejected,"Recorded the same declaration twice");
        });
        graph.submitted(graph.generation());
        ensure(seen==2&&graph.stats().cacheHits==pass,"Missing observer or stale recorded callback");
    }
}

void exercise(Device& device,bool timing){
    using Clock=std::chrono::steady_clock;
    auto us=[](auto a,auto b){return std::chrono::duration<double,std::micro>(b-a).count();};
    std::vector<std::array<double,6>> rows;
    constexpr unsigned warmup=32,runs=512;
    rows.reserve(timing?runs:0);
    test::Timer timer(device);
    Endpoint proxy{"projection",TargetKind::XR,extent,fmt,TargetColor::Display,2,usage,projections};
    auto limits=capabilities(device.gpu,extent,2,2,2,1,std::span(&proxy,1));
    ensure(limits.multiviewWidth==device.maxMultiviewViewCount,"Inconsistent Multiview limits");
    auto plan=compile(input(),limits);
    validate(device.gpu,plan);
    auto source=device.image(extent,fmt,usage,2);
    auto projection=device.image(extent,fmt,usage,2);
    auto preview=device.image(extent,fmt,usage,1);
    std::array<Image*,3> sinks{&projection,&source,&preview};
    std::array<Routes,3> routes;
    std::array<Buffer,3> readback;
    // The output buffers still hold their previous, larger allocations.
    std::array<uint8_t,16384> marker{};
    marker.fill(0x71);
    for(auto& dst:readback){
        dst=device.buffer(marker.size(),VK_BUFFER_USAGE_TRANSFER_DST_BIT,true,true);
        dst.write(marker.data(),marker.size());
    }
    Graph graph(device.graphQueue());
    for(unsigned rep=0;rep<(timing?warmup+runs:4);++rep){
        double declarations=0,recorded=0;
        const auto start=Clock::now();
        graph.reset();
        if(timing)timer.stamp(graph,false);
        auto image=gpu::bind(graph,"producer",source);
        BatchImages batch{image};
        graph.task("Known layer order",Kind::Copy,{{image,Use::CopyDst}},[&](VkCommandBuffer cmd){
            for(uint32_t layer=0;layer<2;++layer){
                VkClearColorValue color{};color.float32[(1u-layer)^(rep&1u)]=1.f;color.float32[3]=1.f;
                VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT,0,1,layer,1};
                vkCmdClearColorImage(cmd,source.handle,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&color,1,&range);
            }
        });
        OutputMetrics stats;
        for(uint32_t i=0;i<3;++i){
            auto& t=plan.targets.at(i);
            Id dst=i==1?Id{}:gpu::bind(graph,t.name.c_str(),*sinks[i],i?gpu::Owner::Slot:gpu::Owner::Output);
            Id mapped=routes[i].schedule(graph,t,std::span(&batch,1),dst,stats);
            ensure((mapped.index==image.index)==(i==1),"Invalid alias routing");
            const auto begin=Clock::now();
            const auto bytes=readPixels(graph,device,mapped,readback[i],"Result");
            declarations+=us(begin,Clock::now());
            ensure(bytes==extent.width*extent.height*sinks[i]->layers*4,"Incorrect readback footprint");
        }
        ensure(stats.aliases==1&&stats.blits==2&&stats.copies==2&&stats.clears==1,"Incorrect routing operations");
        ensure(stats.copyBytes==2*32*20*4&&stats.blitInputBytes==2*22*16*4&&
               stats.blitOutputBytes==2*13*16*4&&stats.clearBytes==32*20*4,"Incorrect routing byte counters");
        if(timing)timer.stamp(graph,true);
        const auto built=Clock::now();
        device.immediate([&](VkCommandBuffer cmd){
            const auto begin=Clock::now();
            graph.record(cmd);
            recorded=us(begin,Clock::now());
        });
        graph.submitted(graph.generation());
        const auto finished=Clock::now();
        if(timing&&rep>=warmup)
            rows.push_back({declarations,us(start,built),recorded,us(built,finished)-recorded,us(start,finished),timer.readUs()});
        for(uint32_t i=0;i<3;++i){
            readback[i].invalidate();
            auto* bytes=static_cast<const uint8_t*>(readback[i].mapped);
            for(uint32_t layer=0;layer<sinks[i]->layers;++layer)
                for(uint32_t y=0;y<extent.height;++y)for(uint32_t x=0;x<extent.width;++x){
                    bool marker=i!=2||(y>=2&&y<18&&((x>=2&&x<15)||(x>=17&&x<30)));
                    auto red=(i==2?x<16:i==1?layer==1:layer==0)!=(rep%2==1);
                    ensure(bytes[0]==(marker&&red?255:0)&&bytes[1]==(marker&&!red?255:0)&&
                           !bytes[2]&&bytes[3]==255,"Wrong layer or region coverage");
                    bytes+=4;
                }
            const auto* end=static_cast<const uint8_t*>(readback[i].mapped)+marker.size();
            ensure(std::all_of(bytes,end,[](uint8_t value){return value==0x71;}),"Overwrote readback tail");
        }
    }
    for(const auto& row:rows)
        std::printf("timing_us %.3f %.3f %.3f %.3f %.3f %.3f\n",row[0],row[1],row[2],row[3],row[4],row[5]);
    auto stats=graph.stats();
    std::printf("routes plans=%llu hits=%llu per-frame alias=1 copies=2 blits=2 clear=1\n",
        (unsigned long long)stats.compilations,(unsigned long long)stats.cacheHits);
}
}
int main(int argc,char** argv)try{
    const bool timing=argc==2&&std::string_view(argv[1])=="--timing";
    studio::ensure(argc==1||timing,"Expected --timing or no arguments");
    studio::Device device;
    device.init({},!timing,UINT32_MAX,14);
    attachments(device);
    declaredOrder(device);
    exercise(device,timing);
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"GPU bindings: %s\n",e.what());return 1;
}
