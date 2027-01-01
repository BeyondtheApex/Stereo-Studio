#include "Kernel.hpp"
#include "../QueueGate.hpp"
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>
#ifdef STUDIO_STUDY_CODECS
#include <stb_image.h>
#endif

namespace transfer {
using Clock=std::chrono::steady_clock;
using Path=std::filesystem::path;
using Stage=VkPipelineStageFlags2;
using Access=VkAccessFlags2;
struct Scope {Stage stage{}; Access access{};};
constexpr Scope none{},drawing{VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_READ_BIT|
                                                                  VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT};
constexpr Scope toImage{VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT};
constexpr Scope fromImage{VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_READ_BIT};
constexpr Scope hostRead{VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_READ_BIT};
double duration(Clock::time_point a,Clock::time_point b){
    return std::chrono::duration<double,std::milli>(b-a).count();
}
struct Command {
    Device& d;
    VkQueue queue{};
    uint32_t family{};
    VkCommandPool pool{};
    VkCommandBuffer handle{};
    explicit Command(Device& device):d(device){}
    void init(uint32_t owner){
        family=owner;
        vkGetDeviceQueue(d.dev,owner,0,&queue);
        VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        ci.queueFamilyIndex=owner;
        STUDIO_VK(vkCreateCommandPool(d.dev,&ci,nullptr,&pool));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool=pool;
        ai.commandBufferCount=1;
        STUDIO_VK(vkAllocateCommandBuffers(d.dev,&ai,&handle));
    }
    void begin(){
        STUDIO_VK(vkResetCommandPool(d.dev,pool,0));
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        info.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        STUDIO_VK(vkBeginCommandBuffer(handle,&info));
    }
    ~Command(){vkDestroyCommandPool(d.dev,pool,nullptr);}
};
// A single dependency chain with a monotonic point for each transfer or
// shader submission. All commands and resources retire on its final point.
struct Chain {
    Device& d;
    VkSemaphore done{};
    uint64_t issued{},retired{};
    explicit Chain(Device& device):d(device){
        VkSemaphoreTypeCreateInfo timeline{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        timeline.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo create{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,&timeline};
        STUDIO_VK(vkCreateSemaphore(d.dev,&create,nullptr,&done));
    }
    VkResult wait(uint64_t timeout){
        VkSemaphoreWaitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        info.semaphoreCount=1;
        info.pSemaphores=&done;
        info.pValues=&issued;
        auto result=vkWaitSemaphores(d.dev,&info,timeout);
        if(result==VK_SUCCESS)retired=issued;
        return result;
    }
    void submit(Command& op,bool dependency){
        STUDIO_VK(vkEndCommandBuffer(op.handle));
        VkCommandBufferSubmitInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        command.commandBuffer=op.handle;
        VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        signal.semaphore=done;
        signal.value=issued+1;
        signal.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        auto wait=signal;
        wait.value=issued;
        VkSubmitInfo2 info{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        info.commandBufferInfoCount=info.signalSemaphoreInfoCount=1;
        info.pCommandBufferInfos=&command;
        info.pSignalSemaphoreInfos=&signal;
        if(dependency&&issued){
            info.waitSemaphoreInfoCount=1;
            info.pWaitSemaphoreInfos=&wait;
        }
        // This standalone probe exclusively owns the requested transfer
        // queue. Synchronize the shared graphics queue through Device.
        std::unique_lock lock(d.queueMutex,std::defer_lock);
        if(op.queue==d.queue)lock.lock();
        STUDIO_VK(vkQueueSubmit2(op.queue,1,&info,{}));
        ++issued;
    }
    ~Chain(){
        if(retired!=issued)wait(UINT64_MAX);
        vkDestroySemaphore(d.dev,done,nullptr);
    }
};
struct Row {
    uint32_t index;
    double frame,submit,wait,put,get;
    uint64_t point;
};
int decode(const Path& source,const Path& out){
#ifdef STUDIO_STUDY_CODECS
    const auto n=std::filesystem::file_size(source);
    ensure(n>0&&n<32u*1024*1024,"Unexpected asset size");
    std::vector<uint8_t> data(n);
    std::ifstream encoded(source,std::ios::binary);
    ensure(bool(encoded.read(reinterpret_cast<char*>(data.data()),n)),"Truncated image");
    int w{},h{};
    ensure(stbi_info_from_memory(data.data(),int(n),&w,&h,nullptr)&&w>0&&w<=4096&&h>0&&h<=4096,
           "Unexpected asset dimensions");
    std::unique_ptr<uint8_t,decltype(&stbi_image_free)> rgba(
        stbi_load_from_memory(data.data(),int(n),&w,&h,nullptr,4),&stbi_image_free);
    ensure(bool(rgba),"Cannot decode asset");
    std::ofstream raw(out,std::ios::binary);
    ensure(bool(raw.write(reinterpret_cast<char*>(rgba.get()),size_t(w)*h*4)),"Cannot save asset");
    std::cout<<w<<' '<<h<<'\n';
    return 0;
#else
    return 77;
#endif
}
struct Probe {
    Device& d;
    const Capabilities& api;
    const VkExtent3D size;
    const size_t bytes;
    Image image;
    Buffer staging,download;
    std::vector<uint32_t> input,result;
    Kernel shader;
    Command graphics,write,read;
    Chain chain;
    uint64_t copies{},releases{},acquires{},sent{},received{};
    Probe(Device& device,const Capabilities& features,uint32_t w,uint32_t h,const Path& asset,bool needsRead=true):
        d(device),api(features),size{w,h,1},bytes(size_t(w)*h*4),
        image(d.image({w,h},format,storage|(api.direct?host:(upload|capture)))),
        input(bytes/4),result(needsRead?bytes/4:0),shader(d),graphics(d),write(d),read(d),chain(d){
        graphics.init(d.family);
        shader.prepare(image.view);
        if(api.direct){
            VkHostImageLayoutTransitionInfo initial{VK_STRUCTURE_TYPE_HOST_IMAGE_LAYOUT_TRANSITION_INFO};
            initial.image=image.handle;
            initial.newLayout=general;
            initial.subresourceRange=range;
            STUDIO_VK(api.transition(d.dev,1,&initial));
        }else{
            staging=d.buffer(bytes,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,true);
            if(needsRead)download=d.buffer(bytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT,true,true);
            if(api.separate){
                write.init(api.transfer);
                read.init(api.transfer);
                ensure(api.transfer!=d.family&&graphics.queue!=read.queue,"Transfer route not independent");
            }
        }
        if(!asset.empty()){
            ensure(std::filesystem::file_size(asset)==bytes,"Unexpected static stream size");
            std::ifstream raw(asset,std::ios::binary);
            ensure(bool(raw.read(reinterpret_cast<char*>(input.data()),bytes)),"Cannot load static stream");
        }else for(uint32_t i=0;i<input.size();i++){
            const uint32_t x=i%w,y=i/w;
            input[i]=((x*37+y*11)&255u)|(((y*29+x*7)&255u)<<8)|(((x+y*3)&255u)<<16)|((x^y)<<24);
        }
    }
    void barrier(Command& cmd,Scope before,Scope after,VkImageLayout oldLayout,VkImageLayout newLayout,
                 uint32_t from=unused,uint32_t to=unused){
        if(from!=unused){
            ensure(from!=to&&(cmd.family==from||cmd.family==to),"Invalid ownership handoff");
            if(cmd.family==from){after=none;++releases;}
            else{before=none;++acquires;}
        }
        VkImageMemoryBarrier2 imageBarrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        imageBarrier.srcStageMask=before.stage;
        imageBarrier.srcAccessMask=before.access;
        imageBarrier.dstStageMask=after.stage;
        imageBarrier.dstAccessMask=after.access;
        imageBarrier.oldLayout=oldLayout;
        imageBarrier.newLayout=newLayout;
        imageBarrier.srcQueueFamilyIndex=from;
        imageBarrier.dstQueueFamilyIndex=to;
        imageBarrier.image=image.handle;
        imageBarrier.subresourceRange=range;
        VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        info.imageMemoryBarrierCount=1;
        info.pImageMemoryBarriers=&imageBarrier;
        vkCmdPipelineBarrier2(cmd.handle,&info);
    }
    void uploadHost(){
        sent+=bytes;
        if(!api.direct){staging.write(input.data(),bytes);return;}
        VkMemoryToImageCopy region{VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY};
        region.pHostPointer=input.data();
        region.imageSubresource=layer;
        region.imageExtent=size;
        VkCopyMemoryToImageInfo info{VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO};
        info.dstImage=image.handle;
        info.dstImageLayout=general;
        info.regionCount=1;
        info.pRegions=&region;
        STUDIO_VK(api.put(d.dev,&info));
    }
    void readHost(){
        received+=bytes;
        if(!api.direct){
            download.invalidate();
            std::memcpy(result.data(),download.mapped,bytes);
            return;
        }
        VkImageToMemoryCopy region{VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY};
        region.pHostPointer=result.data();
        region.imageSubresource=layer;
        region.imageExtent=size;
        VkCopyImageToMemoryInfo info{VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO};
        info.srcImage=image.handle;
        info.srcImageLayout=general;
        info.regionCount=1;
        info.pRegions=&region;
        STUDIO_VK(api.get(d.dev,&info));
    }
    void copy(Command& op,bool toGpu){
        VkBufferImageCopy region{};
        region.imageExtent=size;
        region.imageSubresource=layer;
        if(toGpu)vkCmdCopyBufferToImage(op.handle,staging.handle,image.handle,destination,1,&region);
        else{
            vkCmdCopyImageToBuffer(op.handle,image.handle,source,download.handle,1,&region);
            VkMemoryBarrier2 visible{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            visible.srcStageMask=toImage.stage;
            visible.srcAccessMask=toImage.access;
            visible.dstStageMask=hostRead.stage;
            visible.dstAccessMask=hostRead.access;
            VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            info.memoryBarrierCount=1;
            info.pMemoryBarriers=&visible;
            vkCmdPipelineBarrier2(op.handle,&info);
        }
        ++copies;
    }
    void work(bool first,bool final,bool put,bool get,bool captureOnly,bool uploadOnly,
              VkQueryPool ticks={},uint32_t origin=0){
        const auto stamp=[&](Command& cmd,uint32_t offset){
            if(ticks)vkCmdWriteTimestamp2(cmd.handle,VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,ticks,origin+offset);
        };
        auto& owner=graphics;
        if(api.direct){
            owner.begin();
            if(!put)barrier(owner,drawing,drawing,general,general);
            shader.record(owner.handle,size);
            if(get)barrier(owner,drawing,hostRead,general,general);
            chain.submit(owner,false);
            return;
        }
        const auto transfer=api.separate?api.transfer:unused;
        const auto compute=api.separate?d.family:unused;
        auto& in=api.separate?write:owner;
        auto& out=api.separate?read:owner;
        if(put){
            in.begin();
            if(first)barrier(in,none,toImage,VK_IMAGE_LAYOUT_UNDEFINED,destination);
            else if(uploadOnly)barrier(in,drawing,toImage,general,destination,compute,transfer);
            else barrier(in,fromImage,toImage,source,destination);
            if(uploadOnly)stamp(in,0);
            copy(in,true);
            if(uploadOnly)stamp(in,1);
            barrier(in,toImage,drawing,destination,general,transfer,compute);
            if(api.separate){
                chain.submit(in,true);
                owner.begin();
                barrier(owner,toImage,drawing,destination,general,transfer,compute);
            }
        }else{
            owner.begin();
            barrier(owner,fromImage,drawing,source,general,transfer,compute);
        }
        stamp(owner,2);
        shader.record(owner.handle,size);
        stamp(owner,3);
        if(!get){
            if(api.separate&&!final)barrier(owner,drawing,toImage,general,destination,compute,transfer);
            chain.submit(owner,api.separate);
            return;
        }
        barrier(owner,drawing,fromImage,general,source,compute,transfer);
        if(api.separate){
            chain.submit(owner,true);
            out.begin();
            barrier(out,drawing,fromImage,general,source,compute,transfer);
        }
        if(captureOnly)stamp(out,0);
        copy(out,false);
        if(captureOnly)stamp(out,1);
        if(api.separate&&captureOnly&&!final)barrier(out,fromImage,drawing,source,general,transfer,compute);
        chain.submit(out,api.separate);
    }
    void compare(bool changed){
        for(size_t i=0;i<input.size();++i){
            const auto p=input[i];
            const auto transformed=(p&0xff000000u)|((p&0xff00u)<<8)|((p&0xff0000u)>>8)|((~p)&255u);
            ensure(result[i]==(changed?transformed:p),"Incorrect capture or stale image");
        }
    }
    void run(const Path& folder,std::string_view workload,bool check,uint32_t warm,uint32_t frames){
        const bool captureOnly=workload=="read",uploadOnly=workload=="upload";
        ensure(captureOnly||uploadOnly||workload=="cycle","Invalid transfer workload");
        std::vector<Row> rows;
        rows.reserve(frames);
        const auto count=warm+frames;
        for(uint32_t i=0;i<count;++i){
            const bool put=!captureOnly||!i;
            const bool get=!uploadOnly||(check&&i+1==count);
            ensure(chain.issued==chain.retired,"Reusing an incomplete transfer slot");
            if(put&&!uploadOnly)input[0]=0x12340000u+i;
            const auto begin=Clock::now();
            if(put)uploadHost();
            const auto filled=Clock::now();
            work(!i,i+1==count,put,get,captureOnly,uploadOnly);
            const auto submitted=Clock::now();
            STUDIO_VK(chain.wait(20'000'000'000ull));
            const auto retired=Clock::now();
            if(get)readHost();
            const auto end=Clock::now();
            if(check&&get)compare(!captureOnly||i%2==0);
            if(i>=warm)rows.push_back({i,duration(begin,end),duration(filled,submitted),
                                      duration(submitted,retired),duration(begin,filled),duration(retired,end),chain.retired});
        }
        ensure(releases==acquires,"Unpaired queue-family handoff");
        const auto sendCount=captureOnly?1:count;
        const auto receiveCount=uploadOnly?uint32_t(check):count;
        ensure(sent==bytes*sendCount&&received==bytes*receiveCount&&
               copies==(api.direct?0:sendCount+receiveCount)&&
               chain.issued==(api.separate?count+sendCount+receiveCount:count),"Unexpected transfer count");
        uint64_t reached{};
        STUDIO_VK(vkGetSemaphoreCounterValue(d.dev,chain.done,&reached));
        ensure(chain.issued==reached,"Incomplete transfer timeline");
        std::ofstream csv(folder/"samples.csv");
        csv<<"index,frame_ms,submit_ms,wait_ms,put_ms,get_ms,point\n";
        csv.precision(10);
        for(const auto& r:rows)
            csv<<r.index<<','<<r.frame<<','<<r.submit<<','<<r.wait<<','<<r.put<<','<<r.get<<','<<r.point<<'\n';
        ensure(csv.good(),"Failed to preserve transfer observations");
        if(check){
            std::ofstream pixels(folder/"pixels.bin",std::ios::binary);
            pixels.write(reinterpret_cast<const char*>(result.data()),bytes);
            ensure(pixels.good(),"Failed to write captured image");
        }
        std::cout<<"traffic width="<<size.width<<" height="<<size.height<<" bytes="<<bytes
                 <<" sent="<<sent<<" received="<<received<<" copies="<<copies<<" handoffs="<<releases
                 <<" submits="<<chain.issued<<" staging="<<(api.direct?0:bytes*2)
                 <<" owner="<<(api.separate?api.transfer:d.family)<<" graphics="<<d.family<<'\n';
    }
};
#include "Stream.inl"
}
int main(int argc,char** argv)try{
    using namespace transfer;
    if(argc==4&&std::string_view(argv[1])=="--decode")return decode(argv[2],argv[3]);
    ensure(argc==9||argc==10,"Expected queue, workload, pass, folder, dimensions, warmup, samples, optional asset");
    std::string_view route=argv[1],kind=argv[3];
    const bool disable=route.starts_with("without-");
    if(disable)route.remove_prefix(8);
    const auto w=std::stoul(argv[5]),h=std::stoul(argv[6]),warm=std::stoul(argv[7]),count=std::stoul(argv[8]);
    ensure(w&&h&&w<=4096&&h<=4096&&count&&count<=65536&&warm<=65536,"Invalid test dimensions");
    ensure(kind=="time"||kind=="api"||kind=="verify"||kind=="ticks","Unknown test pass");
    Device d;
    Capabilities caps;
    bool available=caps.init(d,route,kind=="verify",disable);
    if(disable){
        ensure(!available&&!caps.separate&&!caps.direct&&!caps.put&&!caps.get&&!caps.transition,
               "Disabled optional feature reached device operations");
        available=true;
        std::cout<<"fallback blocked="<<route<<" actual=shared\n";
    }
    const auto load=std::string_view(argv[2]);
    if(available&&kind=="ticks")
        available=d.calibratedClock!=CalibratedClock::None&&d.timestampBits==64&&(!caps.separate||caps.transferBits==64);
    if(available&&(load=="stream-read"||load=="stream-upload")){
        stream(d,caps,w,h,argc==10?Path(argv[9]):Path(),argv[4],load=="stream-upload",kind,warm,count);
    }else if(available){
        ensure(kind!="ticks","Ticks require a pipelined workload");
        Probe probe(d,caps,w,h,argc==10?Path(argv[9]):Path());
        probe.run(argv[4],argv[2],kind=="verify",warm,count);
    }
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Transfer validation diagnostics");
    return available?0:77;
}catch(const std::exception& e){
    std::cerr<<"Transfer: "<<e.what()<<'\n';
    return 1;
}
