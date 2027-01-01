#include "Resources.hpp"
#include "RayScene.hpp"
#include "Transfers.hpp"
#include "gpu/Device.hpp"
#include "gpu/Allocations.hpp"
#include <atomic>
#include <chrono>
#include <vulkan/utility/vk_format_utils.h>
#include <algorithm>
#include <bit>
#include <deque>
#include <format>
#include <limits>
#include <mutex>
#include <string>
#include <vector>

namespace studio::gpu {
namespace {
void require(bool value,const char* message){
    if(!value)throw std::invalid_argument(message);
}
constexpr bool shared(Owner owner){
    return owner==Owner::History||owner==Owner::Persistent||owner==Owner::Static;
}
bool supported(Owner owner){
    return shared(owner)||owner==Owner::Transient||owner==Owner::Slot;
}
constexpr auto srcUsage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
constexpr auto dstUsage=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
bool supportedFormat(VkFormat f){
    if(blockTexture(f))return true;
    if(vkuFormatIsDepthOrStencil(f))return f==VK_FORMAT_D32_SFLOAT;
    return vkuFormatTexelBlockSize(f)&&!vkuFormatIsCompressed(f)&&!vkuFormatIsMultiplane(f)&&
           !vkuFormatIsSinglePlane_422(f)&&vkuFormatTexelsPerBlock(f)==1;
}
struct Alias {
    VkImageViewType type{};
    VkImageSubresourceRange range{};
    Image owner; // Holds only the view. Storage stays with Physical.
};
struct Physical;
}
struct ImageScope {
    std::weak_ptr<Physical> storage;
    VkImageView view{};
    VkImageViewType type{};
    VkImageSubresourceRange range{};
};
namespace {
struct Publications {
    std::mutex mutex;
    std::vector<std::shared_ptr<const ImageScope>> scopes;
};
struct Physical {
    std::shared_ptr<const void> lease;
    Buffer buffer;
    Image image;
    std::vector<ByteRange> initialized;
    std::vector<VkImageLayout> layouts;
    std::vector<Alias> aliases;
    std::unique_ptr<Publications> published;
};
struct Allocation {
    Owner owner{};
    std::string name;
    VkDeviceSize bytes{};
    VkBufferUsageFlags usage{};
    std::optional<allocation::ImageRequest> image;
    Physical retained;
    std::vector<std::shared_ptr<Physical>> outputs;
    Physical& backing(uint32_t slot,Physical& local){
        if(!outputs.empty())return *outputs[outputs.size()==1?0:slot];
        return shared(owner)?retained:local;
    }
};
struct Cell {
    Physical local;
    Id id;
    std::vector<VkImageLayout> working;
    std::vector<ByteRange> initial;
};
struct Host {
    Buffer buffer;
    VkDeviceSize length{};
    std::span<const std::byte> contents(){
        buffer.invalidate(0,length);
        return {static_cast<const std::byte*>(buffer.mapped),size_t(length)};
    }
};
struct Lease {
    std::string name;
    std::shared_ptr<const void> pin;
    uint32_t resource{};
    VkAccelerationStructureKHR query{};
    SampledImage sampled{};
    Producer producer{};
    VkImageLayout layout{};
    std::vector<VkImageLayout> layouts;
};
// Store large native descriptors in slot-local contiguous storage. Graph
// callbacks fit inline and recover the packet by index after vector growth.
struct Transfer {
    VkImage source{},target{};
    VkBuffer buffer{};
    VkFilter filter{};
    VkClearValue value{};
    union {
        VkImageSubresourceRange range{};
        VkBufferImageCopy pixels;
        VkImageCopy copy;
        VkImageBlit blit;
        VkImageResolve resolve;
    };
};
struct Slot {
    struct Migration { uint32_t index;uint64_t copied;VkDeviceSize limit; };
    std::vector<Migration> migrations;
    std::vector<Cell> cells;
    std::vector<Transfer> transfers;
    std::vector<Host> uploads,readbacks;
    std::deque<Lease> imports;
    // imports is a deque so both graph layout pointers and these pointers
    // remain stable until release. The graph IDs are local to a recording.
    std::vector<const Lease*> samplesById;
    std::vector<std::shared_ptr<const void>> indexLeases;
    std::vector<RayPublication*> builds;
    uint32_t uploaded{},downloaded{},imported{};
    TimelinePoint pending{};
    uint64_t generation{};
    bool complete{};
    Host& checked(ReadTicket ticket){
        require((pending||complete)&&generation==ticket.generation&&ticket.entry<downloaded,
                "Stale or unsubmitted GPU readback");
        auto& host=readbacks[ticket.entry];
        require(host.buffer.identity==ticket.allocation,"Foreign GPU readback allocation");
        return host;
    }
    void release(){
        for(auto* publication:builds)publication->recording=false;
        builds.clear();
        for(size_t n=0;n<imported;++n)imports[n].pin.reset();
        indexLeases.clear();
        samplesById.clear();
        imported=0;
    }
};
void copyNode(Graph& graph,Binding source,Binding destination){
    const auto src=graph.resolve(source),dst=graph.resolve(destination);
    require(src.bytes==dst.bytes,"GPU copy size mismatch");
    const VkBufferCopy region{src.offset,dst.offset,src.bytes};
    graph.task("Buffer copy",Kind::Copy,{source,destination},
        [a=src.handle,b=dst.handle,region](VkCommandBuffer cmd){vkCmdCopyBuffer(cmd,a,b,1,&region);});
}
}
// Jobs own the reservation, never a pointer to the pool. Only destruction
// waits for an allocation already in progress. A queued job is invalidated
// before it can dereference the device. Published buffers are claimed once.
struct Growth::State {
    enum class Phase : uint8_t { Queued,Allocating,Ready,Canceling,Releasing,Released };
    std::atomic<Phase> phase{Phase::Queued};
    Device& device;
    const uint32_t index;
    const uint64_t serial,source;
    const VkDeviceSize capacity,reservation,limit;
    const VkBufferUsageFlags usage;
    Buffer candidate;
    uint64_t elapsed{};

    State(Device& d,uint32_t i,uint64_t generation,const Buffer& old,VkDeviceSize bytes,
          VkDeviceSize reserved,VkDeviceSize budget):
        device(d),index(i),serial(generation),source(old.identity),capacity(bytes),
        reservation(reserved),limit(budget),usage(old.usage){}

    void release()noexcept{
        candidate.clear();
        phase.store(Phase::Released,std::memory_order_release);
        phase.notify_all();
    }
    void cancel()noexcept{
        auto status=phase.load();
        for(;;){
            if(status!=Phase::Queued&&status!=Phase::Allocating&&status!=Phase::Ready)return;
            const auto next=status==Phase::Allocating?Phase::Canceling:Phase::Releasing;
            if(phase.compare_exchange_weak(status,next)){
                if(next==Phase::Releasing)release();
                return;
            }
        }
    }
    void drain()noexcept{
        cancel();
        for(auto state=phase.load();state!=Phase::Released;state=phase.load())phase.wait(state);
    }
};
Growth::Growth(std::shared_ptr<State> request):state(std::move(request)){}
Growth& Growth::operator=(Growth&& other)noexcept{
    if(this!=&other){
        if(state)state->cancel();
        state=std::move(other.state);
    }
    return *this;
}
Growth::~Growth(){if(state)state->cancel();}
uint64_t Growth::generation()const noexcept{return state?state->serial:0;}
bool Growth::ready()const noexcept{return state&&state->phase.load()==State::Phase::Ready;}
uint64_t Growth::allocationNanos()const noexcept{return ready()?state->elapsed:0;}
Growth Growth::operator()(std::stop_token stop){
    using Clock=std::chrono::steady_clock;
    using Phase=State::Phase;
    auto expected=Phase::Queued;
    require(state&&state->phase.compare_exchange_strong(expected,Phase::Allocating),
            "Missing, stale or already processed growth request");
    try{
        require(!stop.stop_requested(),"Canceled growth request");
        const auto start=Clock::now();
        state->candidate=state->device.buffer(state->capacity,state->usage);
        state->elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count();
        VmaAllocationInfo info{};
        vmaGetAllocationInfo(state->device.allocator,state->candidate.allocation,&info);
        require(info.size<=state->reservation,"Buffer exceeded its Vulkan memory requirements");
        require(!stop.stop_requested(),"Canceled growth result");
    }catch(...){
        state->release();
        throw;
    }
    expected=Phase::Allocating;
    if(!state->phase.compare_exchange_strong(expected,Phase::Ready)){
        state->release();
        throw std::invalid_argument("Retired growth request");
    }
    return std::move(*this);
}

struct Resources::Impl : DeferredOwner<Impl> {
    Device& device;
    Queue owner;
    std::deque<Allocation> allocations;
    std::vector<Index> writers;
    std::vector<Slot> slots;
    ResourceStats stats{},pending{};
    std::vector<Physical*> images;
    std::vector<std::pair<VkFormat,VkFormatFeatureFlags>> formats;
    Graph* active{};
    bool orphaned{},debugNames{};
    uint32_t current{};
    std::vector<std::shared_ptr<Growth::State>> requests;
    VkDeviceSize migrationLimit{UINT64_MAX};
    bool constrained(){
        if(requests.empty())return migrationLimit!=UINT64_MAX;
        std::erase_if(requests,[](const auto& request){
            return request->phase.load()==Growth::State::Phase::Released;
        });
        return !requests.empty()||migrationLimit!=UINT64_MAX;
    }
    void admit(VkDeviceSize incoming,VkDeviceSize limit=UINT64_MAX)const{
        limit=std::min(limit,migrationLimit);
        auto live=stats.allocatedBytes;
        for(const auto& request:requests){
            if(request->phase.load()==Growth::State::Phase::Released)continue;
            limit=std::min(limit,request->limit);
            require(live<=limit&&request->reservation<=limit-live,"Reserved GPU memory exceeds peak budget");
            live+=request->reservation;
        }
        require(live<=limit&&incoming<=limit-live,"GPU allocation exceeds peak budget");
    }
    Impl(Device& d,uint32_t count,Queue q):DeferredOwner(d.dev),device(d),owner(q),slots(count){}
    Slot& checked(uint32_t index){
        require(index<slots.size(),"GPU slot index outside pool");
        return slots[index];
    }
    Slot& slot(){
        require(active&&active->generation()==slots[current].generation,"Stale or absent GPU slot");
        return slots[current];
    }
    Allocation& spec(Index index){
        require(index<allocations.size(),"Unknown GPU allocation");
        return allocations[index];
    }
    Graph& graph(){slot();return *active;}
    template<class RecordTransfer>
    void operation(const char* label,std::initializer_list<Binding> bindings,const Transfer& transfer,RecordTransfer record){
        auto& list=slot().transfers;
        auto index=list.size();
        list.push_back(transfer);
        active->task(label,Kind::Copy,bindings,[&list,index,record](VkCommandBuffer cmd){
            record(cmd,list[index]);
        });
    }
    VkFormatFeatureFlags features(VkFormat format){
        for(auto& [f,bits]:formats)if(f==format)return bits;
        VkFormatProperties props{};
        vkGetPhysicalDeviceFormatProperties(device.gpu,format,&props);
        formats.emplace_back(format,props.optimalTilingFeatures);
        return props.optimalTilingFeatures;
    }
    uint64_t allocated(VmaAllocation allocation)const{
        if(!allocation)return 0;
        VmaAllocationInfo info{};
        vmaGetAllocationInfo(device.allocator,allocation,&info);
        return info.size;
    }
    void account(VmaAllocation next,VmaAllocation previous={}){
        ++stats.allocations;
        stats.allocatedBytes+=allocated(next);
        stats.peakBytes=std::max(stats.peakBytes,stats.allocatedBytes);
        if(previous){++stats.growths;stats.allocatedBytes-=allocated(previous);}
    }
    VkImageView aliasView(Physical&,VkImageSubresourceRange,VkImageViewType,const char* name);
    void ensureBuffer(Buffer& b,VkDeviceSize bytes,VkBufferUsageFlags usage,const std::string* name,
                      bool host=false,bool read=false){
        if(b.bytes>=bytes){++stats.reuses;return;}
        if(constrained())admit(allocation::bytes(device,allocation::bufferInfo(bytes,usage)));
        auto next=device.buffer(bytes,usage,host,read);
        account(next.allocation,b.allocation);
        b=std::move(next);
        if(debugNames&&name)device.debugName(b,name->c_str());
    }
    void releaseMigrations(Slot& slot){
        // A canceled frame still holds the candidate. After submission the
        // same cell instead owns the replaced allocation through its completion point.
        for(const auto& step:slot.migrations){
            auto& retired=slot.cells[step.index].local.buffer;
            stats.allocatedBytes-=allocated(retired.allocation);
            retired.clear();
        }
        if(!slot.migrations.empty()){
            slot.migrations.clear();
            if(migrationLimit!=UINT64_MAX){
                migrationLimit=UINT64_MAX;
                for(const auto& s:slots)for(const auto& step:s.migrations)
                    migrationLimit=std::min(migrationLimit,step.limit);
            }
        }
    }
    Host& stage(VkDeviceSize bytes,bool read){
        auto& s=slot();
        auto& list=read?s.readbacks:s.uploads;
        auto& n=read?s.downloaded:s.uploaded;
        if(n==list.size())list.emplace_back();
        auto& host=list[n];
        ensureBuffer(host.buffer,bytes,read?dstUsage:srcUsage,nullptr,true,read);
        host.length=bytes;
        ++n;
        return host;
    }
};
Resources::Resources(Device& d,uint32_t slots):Resources(d,slots,d.graphQueue()){}
Resources::Resources(Device& d,uint32_t slots,Queue owner){
    require(d.dev&&d.owns(owner)&&d.allocator&&slots,"GPU resources need a device queue and slots");
    impl=std::make_unique<Impl>(d,slots,owner);
}
void Resources::enableDebugNames(){
    require(impl->allocations.empty()&&!impl->active,"Set debug names before declaring allocations");
    impl->debugNames=impl->device.debugLabels.setName!=nullptr;
}
Resources::~Resources(){
    if(impl->active)impl->active->detach(impl->active);
    // Queued jobs are invalidated before joining active VMA allocations.
    for(auto& request:impl->requests)request->cancel();
    for(auto& request:impl->requests)request->drain();
    // Only destruction drains outstanding users. Normal slot reuse is nonblocking.
    for(auto& s:impl->slots)if(s.pending){
        auto& device=impl->device;
        const auto result=device.finish(s.pending);
        if(!terminal(result)){
            retain(device.failedSubmissions,impl,result);
            return;
        }
    }
}
Resources::Index Resources::buffer(VkDeviceSize bytes,VkBufferUsageFlags usage,Owner owner,std::string_view name){
    auto& p=*impl;
    constexpr VkBufferUsageFlags allowed=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|
        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT|
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    constexpr auto rayBits=VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT|
                           VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    const auto enabled=allowed|(p.device.raySupport?rayBits:0u);
    require(!p.active&&bytes&&bytes<=p.device.maxBufferSize&&usage&&!(usage&~enabled)&&supported(owner),
            "Invalid GPU buffer declaration");
    require(owner!=Owner::Static||(usage&dstUsage),"Immutable buffer needs transfer destination usage");
    require(p.allocations.size()<UINT32_MAX,"Too many GPU allocations");
    Allocation a{};
    a.owner=owner;a.name=name.empty()?"Buffer":name;a.bytes=bytes;a.usage=usage;
    p.allocations.push_back(std::move(a));
    return Index(p.allocations.size()-1);
}
Resources::Index Resources::image(VkExtent2D extent,VkFormat format,VkImageUsageFlags usage,uint32_t layers,
                                  uint32_t mips,VkSampleCountFlagBits samples,Owner owner,std::string_view name,ImageShape shape){
    auto& p=*impl;
    constexpr VkImageUsageFlags allowed=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|
        VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT|VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    require(!p.active&&supportedFormat(format)&&!(usage&~allowed)&&supported(owner),"Invalid GPU image declaration");
    if(usage&VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT){
        constexpr VkImageUsageFlags attachment=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
        require((usage&attachment)&&!(usage&~(attachment|VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT))&&!shared(owner),
                "Transient attachment flags cannot preserve contents or include transfers");
    }
    require(owner!=Owner::Static||(usage&VK_IMAGE_USAGE_TRANSFER_DST_BIT),
            "Immutable image needs transfer destination usage");
    require(!(usage&VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)||format==VK_FORMAT_D32_SFLOAT,
            "Depth attachments require D32 float");
    require(!(usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)||format!=VK_FORMAT_D32_SFLOAT,
            "Depth format used for a color attachment");
    require(samples==VK_SAMPLE_COUNT_1_BIT||!(usage&VK_IMAGE_USAGE_STORAGE_BIT),
            "Multisampled storage images are not enabled");
    require(p.allocations.size()<UINT32_MAX,"Too many GPU allocations");
    Allocation a{};
    a.owner=owner;a.name=name.empty()?"Image":name;
    a.image.emplace(p.device,extent,format,usage,layers,mips,samples,shape);
    p.allocations.push_back(std::move(a));
    return Index(p.allocations.size()-1);
}
bool Resources::grow(Index index,VkDeviceSize bytes){
    auto& p=*impl;auto& a=p.spec(index);
    require(!p.active&&a.bytes&&bytes&&bytes<=p.device.maxBufferSize,"Invalid GPU buffer growth");
    if(bytes<=a.bytes)return false;
    require(!a.retained.buffer.handle,"Explicit migration is required to grow an initialized shared buffer");
    a.bytes=bytes;
    return true;
}
Growth Resources::requestGrowth(Index index,VkDeviceSize bytes,VkDeviceSize peakLimit){
    auto& p=*impl;auto& a=p.spec(index);auto& old=a.retained.buffer;
    require((a.owner==Owner::Persistent||a.owner==Owner::History)&&a.bytes&&old.handle,
            "Migration needs an allocated persistent or history buffer");
    require((!p.active||!p.slot().cells[index].id)&&bytes>a.bytes&&bytes<=p.device.maxBufferSize,
            "Migrate before binding and increase capacity");
    require((a.usage&(srcUsage|dstUsage))==(srcUsage|dstUsage),"Migration needs both transfer usages");
    p.constrained();
    const auto reservation=allocation::bytes(p.device,allocation::bufferInfo(bytes,a.usage));
    p.admit(reservation,peakLimit);
    static std::atomic_uint64_t serial{};
    auto request=std::make_shared<Growth::State>(p.device,index,
        serial.fetch_add(1,std::memory_order_relaxed)+1,old,bytes,reservation,peakLimit);
    // Keep even a superseded allocation counted until the worker releases it.
    // A failed new admission cannot invalidate an earlier valid request.
    p.requests.push_back(request);
    for(const auto& oldRequest:p.requests)if(oldRequest!=request&&oldRequest->index==index)
        oldRequest->cancel();
    return Growth(std::move(request));
}
void Resources::cancelGrowth(Index index){
    auto& p=*impl;p.spec(index);
    for(auto& request:p.requests)if(request->index==index)request->cancel();
}
GrowthStats Resources::pendingGrowth()const noexcept{
    using Phase=Growth::State::Phase;
    GrowthStats result{};
    for(const auto& request:impl->requests){
        switch(request->phase.load()){
        case Phase::Queued:++result.queued;break;
        case Phase::Allocating:++result.allocating;break;
        case Phase::Ready:++result.ready;break;
        case Phase::Canceling:case Phase::Releasing:++result.canceling;break;
        case Phase::Released:continue;
        }
        result.reservedBytes+=request->reservation;
    }
    return result;
}
Id Resources::migrate(Index index,VkDeviceSize bytes){
    impl->slot();
    return migrate(requestGrowth(index,bytes,UINT64_MAX)(std::stop_token{}));
}
Id Resources::migrate(Growth&& prepared){
    using Phase=Growth::State::Phase;
    auto& p=*impl;auto& s=p.slot();
    require(prepared.ready()&&std::ranges::find(p.requests,prepared.state)!=p.requests.end(),
            "Missing, stale or foreign prepared buffer");
    auto& request=*prepared.state;
    const auto index=request.index;
    auto& a=p.spec(index);auto& old=a.retained.buffer;
    auto& cell=s.cells[index];
    require(!cell.id&&old.identity==request.source&&request.capacity>a.bytes&&a.usage==request.usage,
            "Growth request no longer matches the live allocation");
    auto expected=Phase::Ready;
    require(request.phase.compare_exchange_strong(expected,Phase::Releasing),"Growth request is no longer ready");
    const auto limit=request.limit;
    auto next=std::move(request.candidate);
    request.release();
    prepared.state.reset();
    const auto bytes=next.bytes;

    // Keep the current allocation active until submission succeeds. Previous
    // submissions share this queue and may still reference it. The destination
    // uses the otherwise empty per-slot storage of a shared resource.
    cell.initial=a.retained.initialized;
    s.migrations.reserve(s.migrations.size()+1);
    const auto previous=p.active->buffer("Previous buffer allocation",
        {old.handle,0,a.bytes,srcUsage,cell.initial,old.identity},a.owner);
    p.account(next.allocation);
    cell.local.buffer=std::move(next);
    if(p.debugNames)p.device.debugName(cell.local.buffer,a.name.c_str());
    auto& step=s.migrations.emplace_back(Slot::Migration{index,0,limit});
    p.migrationLimit=std::min(p.migrationLimit,limit);
    try{
        const auto& candidate=cell.local.buffer;
        cell.id=p.active->buffer(a.name.c_str(),{candidate.handle,0,bytes,a.usage,{},candidate.identity},a.owner);
        for(auto interval:cell.initial){
            copy(previous,cell.id,interval.bytes,interval.offset,interval.offset);
            step.copied+=interval.bytes;
        }
        return cell.id;
    }catch(...){
        // Do not leave a partially declared copy in a usable graph.
        cancel();
        throw;
    }
}
void Resources::mount(Index index,std::span<const Mounted> slots){
    auto& p=*impl;
    auto& a=p.spec(index);
    require(!p.active&&(a.owner==Owner::Slot||a.owner==Owner::Static)&&slots.size()==p.slots.size(),
            "Shared allocation needs all frame slots");
    for(auto& s:p.slots)require(!s.generation,"Mount shared storage before recording");
    for(auto& v:a.outputs)require(!v->lease,"Duplicate mounted resource");
    std::vector<std::shared_ptr<Physical>> values;
    values.reserve(slots.size());
    for(const auto& v:slots){
        require(v.device==p.device.dev&&v.lease&&bool(v.buffer)!=bool(v.image),"Foreign or unowned shared storage");
        for(auto& prior:values)require(v.buffer?prior->buffer.handle!=v.buffer:prior->image.handle!=v.image,
                                      "Aliased imported frame slots");
        auto& owned=*values.emplace_back(std::make_shared<Physical>());
        owned.lease=v.lease;
        if(a.bytes){
            require(v.buffer&&v.size==a.bytes&&v.usage==a.usage,"Incompatible shared buffer");
            auto& b=owned.buffer;
            b.handle=v.buffer;b.bytes=a.bytes;b.usage=a.usage;
            b.identity=Buffer::freshIdentity();
        }else{
            const auto ci=a.image->description();
            require(v.image&&ci.format==v.format&&ci.usage==v.usage&&ci.arrayLayers==v.layers&&
                    ci.extent.width==v.extent.width&&ci.extent.height==v.extent.height&&ci.extent.depth==1&&
                    ci.mipLevels==1&&ci.samples==VK_SAMPLE_COUNT_1_BIT,"Incompatible shared image");
            owned.image=p.device.external(v.image,v.extent,v.format,v.layers,v.usage);
            if(!a.outputs.empty()&&a.outputs.front()->published)
                owned.published=std::make_unique<Publications>();
            owned.layouts.resize(a.image->subresources());
            if(owned.image.view)++p.stats.views;
        }
    }
    if(p.debugNames)for(const auto& value:values){
        if(a.bytes)p.device.debugName(value->buffer,a.name.c_str());
        else p.device.debugName(value->image,a.name.c_str());
    }
    a.outputs=std::move(values);
}
void Resources::abandonPrefix(TimelinePoint lastUse){
    auto& p=*impl;
    auto& s=p.slot();
    const auto prefix=p.active->partial();
    require(prefix&&s.pending==prefix&&lastUse.timeline==prefix.timeline&&lastUse.value>=prefix.value&&
            p.device.issued(lastUse),"Unconfirmed partial GPU retirement");
    // Completed prefix commands may have changed layouts. Slot resources
    // are fully defined by each new frame. Discard their layouts. Constant
    // resources that were initialized earlier retain their immutable data.
    for(Index i=0;i<s.cells.size();++i){
        auto& c=s.cells[i];if(!c.id)continue;
        auto& a=p.allocations[i];
        if(a.image&&a.owner==Owner::Slot){
            auto& value=a.backing(p.current,c.local);
            std::ranges::fill(value.layouts,VK_IMAGE_LAYOUT_UNDEFINED);
        }
    }
    s.pending=lastUse;s.downloaded=0;
    p.active->detach(p.active);
}
void Resources::allowPublication(Index index,bool subviews){
    auto& p=*impl;auto& a=p.spec(index);
    require(!p.active&&(a.owner==Owner::Slot||a.owner==Owner::Static)&&a.outputs.empty(),
            "Publication requires a fresh slot or immutable allocation");
    for(auto& s:p.slots)require(!s.generation,"Enable publication before recording");
    const size_t n=a.owner==Owner::Static?1:p.slots.size();
    std::vector<std::shared_ptr<Physical>> values(n);
    for(auto& value:values){
        value=std::make_shared<Physical>();
        if(a.image&&subviews)value->published=std::make_unique<Publications>();
    }
    if(a.owner==Owner::Slot)p.writers.push_back(index);
    a.outputs=std::move(values);
}
bool Resources::pinned(uint32_t slot)const{
    auto& p=*impl;
    p.checked(slot);
    for(auto i:p.writers)if(p.allocations[i].outputs[slot].use_count()>1)return true;
    return false;
}
std::shared_ptr<const void> Resources::retainOutput(Index index,uint32_t slot)const{
    auto& p=*impl;auto& a=p.spec(index);auto& s=p.checked(slot);
    require((s.pending||s.complete)&&index<s.cells.size()&&s.cells[index].id&&!a.outputs.empty(),
            "No submitted publication at this slot");
    return a.outputs[a.outputs.size()==1?0:slot];
}
void Resources::begin(Graph& graph,uint32_t slot,TimelinePoint retired){
    auto& p=*impl;auto& s=p.checked(slot);
    const auto q=graph.queue();
    require(!p.orphaned,"GPU resource pool lost its recording before finalization");
    require(p.writers.empty()||!pinned(slot),"GPU slot retained by a reader");
    require(!p.active&&q.sameQueue(p.owner)&&p.device.owns(q),
            "GPU resources need the device's own queue and one active frame");
    require(!graph.recorded()&&s.generation!=graph.generation(),"Reset the GPU graph before beginning a new frame");
    require(bool(retired.timeline)==bool(retired.value),"Incomplete GPU completion point");
    if(s.pending){
        require(!retired||retired==s.pending,"GPU slot belongs to a different submission");
        require(retire(slot),"GPU slot is still in use");
    }else require(!retired,"No pending submission on GPU slot");
    s.cells.resize(p.allocations.size());
    p.pending={};p.images.clear();s.transfers.clear();
    for(auto& c:s.cells)c.id={};
    s.generation=graph.generation();s.complete=false;
    s.uploaded=s.downloaded=0;
    p.current=slot;
    graph.attach(p.active,s.pending,p.orphaned);
}
uint32_t Resources::activeSlot(const Graph& graph)const{
    auto& p=*impl;
    require(p.active==&graph,"GPU resource pool is not recording this graph");
    p.slot();
    return p.current;
}
Id Resources::bind(Index index){
    auto& p=*impl;auto& a=p.spec(index);auto& c=p.slot().cells[index];
    if(c.id)return c.id;
    auto& value=a.backing(p.current,c.local);
    if(a.bytes){
        p.ensureBuffer(value.buffer,a.bytes,a.usage,&a.name);
        auto owner=a.owner;
        if(owner==Owner::Static&&value.initialized.empty()){
            value.initialized.reserve(1);
            owner=Owner::Initialize;
        }
        c.initial=value.initialized;
        // begin() or recycleStatic() proves retirement of discarded
        // allocations. Retained ranges carry their own dependency in Sync.
        c.id=p.active->buffer(a.name.c_str(),
            {value.buffer.handle,0,a.bytes,a.usage,c.initial,value.buffer.identity},owner);
    }else{
        if(!value.image.handle){
            if(p.constrained())p.admit(a.image->required);
            value.layouts.resize(a.image->subresources());
            value.image=a.image->create();
            if(p.debugNames)p.device.debugName(value.image,a.name.c_str());
            p.account(value.image.allocation);
            if(value.image.view)++p.stats.views;
        }else ++p.stats.reuses;
        c.working=value.layouts;
        auto owner=a.owner==Owner::Static&&needsInitialization(index)?Owner::Initialize:a.owner;
        auto& im=value.image;
        c.id=p.active->image(a.name.c_str(),{im.handle,c.working.data(),im.format,im.extent,im.aspect,
            im.layers,im.mips,uint32_t(im.samples),im.usage,c.working,im.shape},owner);
        if(c.id.index>=p.images.size())p.images.resize(size_t(c.id.index)+1);
        p.images[c.id.index]=&value;
    }
    return c.id;
}
bool Resources::needsInitialization(Index index)const{
    auto& p=*impl;auto& a=p.spec(index);
    p.slot();
    if(!shared(a.owner))return true;
    const auto& retained=a.outputs.empty()?a.retained:*a.outputs[a.outputs.size()==1?0:p.current];
    if(a.bytes)return retained.initialized.empty();
    return retained.layouts.empty()||std::ranges::all_of(retained.layouts,[](auto layout){return layout==VK_IMAGE_LAYOUT_UNDEFINED;});
}
void Resources::recycleStatic(std::span<const Index> buffers){
    auto& p=*impl;
    require(!p.active&&!buffers.empty(),"Static recycling needs an idle pool and buffers");
    for(const auto& slot:p.slots)require(!slot.pending,"Static recycling needs all slots retired");
    // Validate the whole set before invalidating any channel. A failed call
    // must leave the old publication readable, including its original bytes.
    for(const auto index:buffers){
        const auto& a=p.spec(index);
        require(a.owner==Owner::Static&&a.bytes&&!a.retained.initialized.empty(),
                "Only published immutable buffers can be recycled");
    }
    for(const auto index:buffers)p.allocations[index].retained.initialized.clear();
}
Id Resources::external(BufferView view,Producer producer,std::shared_ptr<const void> lease,std::string_view name){
    return acquire(view,producer,std::move(lease),name,{});
}
Id Resources::acquire(BufferView view,Producer producer,std::shared_ptr<const void> lease,std::string_view name,
                      VkAccelerationStructureKHR query){
    auto& p=*impl;auto& s=p.slot();
    require(lease&&lease.use_count()&&view.usage,"External GPU input needs usage and a retained owner");
    if(s.imported==s.imports.size())s.imports.emplace_back();
    auto& item=s.imports[s.imported];
    item.name=name.empty()?"External":name;
    const auto roots=p.active->resources().size();
    item.pin=std::move(lease);
    Id id;
    try{
        id=query&&!producer.version?p.active->buffer(item.name.c_str(),view,
                  view.initialized.empty()?Owner::Slot:Owner::Persistent,producer):
                 p.active->importBuffer(item.name.c_str(),view,Owner::External,producer,true,&item.pin);
    }catch(...){item.pin.reset();throw;}
    // A second pool needs its own pin even when a previous pool owns the
    // graph root. Within one slot, reuse the first pin and diagnostic name.
    if(id.index<roots){
        for(uint32_t i=0;i<s.imported;++i)if(s.imports[i].resource==id.index){
            item.pin.reset();
            return id;
        }
    }
    item.resource=id.index;item.query=query;item.sampled={};
    ++s.imported;
    return id;
}
Id Resources::sampled(SampledImage v,Producer producer,std::shared_ptr<const void> lease,std::string_view name,
                      const std::shared_ptr<const void>& indexLease){
    auto& p=*impl;auto& s=p.slot();auto& g=p.graph();
    require(lease&&lease.use_count()&&v.image&&v.view&&producer.queue.sameQueue(g.queue())&&
        producer.version&&producer.origin&&producer.generation&&producer.ready&&!producer.external&&
        producer.ready.timeline==p.device.submittedPoint().timeline&&producer.ready.value<=p.device.latest(),"Missing local image, owner, version or completion point");
    require(v.shape.valid(v.extent,v.layers,v.mips,v.samples)&&v.shape.accepts(v.type,0,v.layers)&&
        v.layers<=p.device.props.limits.maxImageArrayLayers&&
        (v.type!=VK_IMAGE_VIEW_TYPE_CUBE_ARRAY||p.device.images.cubeArray)&&
        v.aspect==(v.format==VK_FORMAT_D32_SFLOAT?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT),
        "Invalid published image shape");
    if(v.scope){
        const auto& scope=*v.scope;
        const auto& range=scope.range;
        require(!scope.storage.owner_before(lease)&&!lease.owner_before(scope.storage)&&
            scope.view==v.view&&scope.type==v.type&&v.layers==range.layerCount&&v.mips==range.levelCount,
            "Invalid published image scope");
        auto& im=scope.storage.lock()->image;
        auto type=im.shape;
        if(type.depth)type.depth=type.slices(range.baseMipLevel);
        type.cube=type.cube&&range.baseArrayLayer%6==0&&range.layerCount%6==0;
        require(im.handle==v.image&&im.format==v.format&&im.samples==v.samples&&type==v.shape&&
            std::max(1u,im.extent.width>>range.baseMipLevel)==v.extent.width&&
            std::max(1u,im.extent.height>>range.baseMipLevel)==v.extent.height,
            "Published image metadata mismatch");
    }
    if(const auto id=g.findImage(v.image)){
        // Only aliases of this slot's own publication may share a graph root.
        require(id.index<s.samplesById.size()&&s.samplesById[id.index],
                "Duplicate image from a different resource owner");
        const auto& other=*s.samplesById[id.index];const auto& a=other.sampled;
        const auto& from=other.producer;
        require(v.view==a.view&&v.shape==a.shape&&v.scope==a.scope&&v.type==a.type&&v.format==a.format&&v.layers==a.layers&&v.samples==a.samples&&v.mips==a.mips&&v.firstMip==a.firstMip&&
            v.extent.width==a.extent.width&&v.extent.height==a.extent.height&&
            producer.origin==from.origin&&producer.generation==from.generation&&producer.version==from.version&&
            producer.ready==from.ready&&lease==other.pin&&!lease.owner_before(other.pin)&&!other.pin.owner_before(lease),
            "Conflicting image publication for one allocation");
        if(indexLease)s.indexLeases.push_back(indexLease);
        return id;
    }
    if(indexLease)s.indexLeases.push_back(indexLease);
    if(s.imported==s.imports.size())s.imports.emplace_back();
    auto& item=s.imports[s.imported];
    item.name=name.empty()?"Sample":name;
    item.layout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    item.layouts.clear();
    if(v.scope&&(v.mips>1||v.layers>1))item.layouts.assign(size_t(v.layers)*v.mips,item.layout);
    s.samplesById.resize(g.resources().size()+1);
    auto id=g.image(item.name.c_str(),{v.image,item.layouts.empty()?&item.layout:item.layouts.data(),
        v.format,v.extent,v.aspect,v.layers,v.mips,v.samples,VK_IMAGE_USAGE_SAMPLED_BIT,item.layouts,v.shape},Owner::Static);
    item.resource=id.index;item.pin=std::move(lease);item.sampled=v;item.query={};item.producer=producer;
    s.samplesById[id.index]=&item;
    ++s.imported;
    return id;
}
void Resources::publish(RayPublication& publication){
    require(!publication.recording&&publication.contents.version!=UINT64_MAX,"Invalid hierarchy publication");
    impl->slot().builds.push_back(&publication);
    publication.recording=true;
}
VkAccelerationStructureKHR Resources::query(const Binding& b)const{
    auto& p=*impl;auto& slot=p.slot();
    auto v=p.active->resolve(b);
    require((b.use==Use::QueryAS||b.use==Use::TraceAS)&&!b.offset&&v.bytes==p.active->resource(b.resource).buffer.bytes,
            "Ray traversal must include all referenced geometry");
    for(uint32_t i=0;i<slot.imported;++i){
        const auto& item=slot.imports[i];
        if(item.resource==b.resource.index&&item.query)return item.query;
    }
    throw std::invalid_argument("Missing top-level acceleration structure lease");
}
std::optional<Id> Resources::tryExternal(BufferView view,Producer producer,TimelinePoint signal,
                                         const std::shared_ptr<const void>& lease,std::string_view name,uint64_t* observed){
    auto& p=*impl;
    auto& graph=p.graph();
    require(lease&&lease.use_count()&&signal,"Missing external lease or readiness point");
    require(producer.external?producer.external->accepts(graph.queue(),view,signal):
            graph.queue().acceptsProducer(producer.queue,signal,producer.writes,view.concurrent),
            "External readiness requires an admitted producer queue");
    require((!producer.ready.timeline&&!producer.ready.value)||producer.ready==signal,
            "Conflicting external completion points");
    producer.ready=signal;
    uint64_t reached{};
    const auto status=signal.query(p.device.dev,&reached);
    if(observed)*observed=reached;
    if(status==VK_NOT_READY)return std::nullopt;
    checkResult(status,"GPU external publication query");
    if(producer.external&&reached!=signal.value)return std::nullopt;
    // Polling never replaces the producer range or its visibility barrier.
    return external(view,producer,lease,name);
}
void Resources::submitted(TimelinePoint point){
    auto& p=*impl;auto& s=p.slot();
    require(point&&s.pending==point&&p.active->completion()==point,
            "GPU publication requires this graph's submitted command buffer");
    for(auto& other:p.slots)require(&other==&s||other.pending!=point,"GPU submission already assigned to another slot");
    auto& graph=*p.active;
    graph.submitted(s.generation);
    for(auto* publication:s.builds){
        auto& producer=publication->contents;
        producer.queue=graph.queue();
        producer.writes={VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                         VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR};
        ++producer.version;
        producer.ready=point;
        publication->recording=false;
    }
    s.builds.clear();
    graph.detach(p.active);
    for(const auto& step:s.migrations){
        auto& a=p.allocations[step.index];
        std::swap(a.retained.buffer,s.cells[step.index].local.buffer);
        a.bytes=a.retained.buffer.bytes;
        ++p.stats.growths;++p.stats.migrations;p.stats.migratedBytes+=step.copied;
    }
    p.stats.copiedBytes+=p.pending.copiedBytes;p.stats.filledBytes+=p.pending.filledBytes;
    p.stats.readbackBytes+=p.pending.readbackBytes;p.stats.uploadBytes+=p.pending.uploadBytes;
    p.stats.blitPixels+=p.pending.blitPixels;p.stats.resolvePixels+=p.pending.resolvePixels;
    for(size_t i=0;i<s.cells.size();++i){
        auto& c=s.cells[i];if(!c.id)continue;
        auto& a=p.allocations[i];auto& value=a.backing(p.current,c.local);
        if(!a.bytes)value.layouts=c.working;
        else if(a.owner==Owner::Static){
            if(value.initialized.empty())value.initialized.push_back({0,a.bytes});
        }else if(shared(a.owner)){
            auto ranges=graph.initialized(c.id);
            value.initialized.assign(ranges.begin(),ranges.end());
        }
    }
}
bool Resources::retire(uint32_t slot){
    auto& p=*impl;auto& s=p.checked(slot);
    require(!p.active||slot!=p.current,"Cannot retire an unsubmitted GPU frame");
    if(!s.pending)return s.complete;
    auto result=p.device.wait(s.pending,0);
    if(result==VK_TIMEOUT)return false;
    checkResult(result,"GPU resource retirement");
    s.pending={};s.complete=true;s.release();
    if(!s.migrations.empty())p.releaseMigrations(s);
    return true;
}
void Resources::cancel(){
    auto& p=*impl;
    if(!p.active)return;
    auto& s=p.slots[p.current];
    if(p.active->generation()==s.generation){
        // Only an unsubmitted recording can roll back. A successful submit
        // may already own the command buffer when another observer fails.
        if(const auto point=p.active->completion()){
            submitted(point);
            return;
        }
        if(const auto prefix=p.active->partial()){
            abandonPrefix(prefix);
            return;
        }
        p.active->reset();
    }
    p.active->detach(p.active);
    p.releaseMigrations(s);
    s.release();s.complete=false;
}

void Resources::upload(Id dst,std::span<const std::byte> data,VkDeviceSize offset){
    auto& p=*impl;p.slot();auto& g=*p.active;
    const Binding target{dst,Use::CopyDst,offset,data.size()};
    g.resolve(target);
    auto& host=p.stage(data.size(),false);
    host.buffer.write(data.data(),data.size());
    const auto id=g.buffer("Upload staging",{host.buffer.handle,0,data.size(),srcUsage},Owner::Upload);
    copyNode(g,{id,Use::CopySrc},target);
    p.pending.uploadBytes+=data.size();
}
void Resources::fill(Id dst,uint32_t value,VkDeviceSize offset,VkDeviceSize bytes){
    auto& p=*impl;p.slot();auto& g=*p.active;
    const Binding target{dst,Use::CopyDst,offset,bytes};
    auto view=g.resolve(target);
    require(!(view.offset%4)&&!(view.bytes%4),"GPU fill uses aligned 32-bit words");
    g.task("Buffer fill",Kind::Copy,{target},[b=view.handle,start=view.offset,n=view.bytes,value](VkCommandBuffer cmd){
        vkCmdFillBuffer(cmd,b,start,n,value);
    });
    p.pending.filledBytes+=view.bytes;
}
void Resources::copy(Id src,Id dst,VkDeviceSize bytes,VkDeviceSize srcOffset,VkDeviceSize dstOffset){
    auto& p=*impl;p.slot();auto& g=*p.active;
    const Binding source{src,Use::CopySrc,srcOffset,bytes};
    auto n=g.resolve(source).bytes;
    copyNode(g,source,{dst,Use::CopyDst,dstOffset,n});
    p.pending.copiedBytes+=n;
}
ReadTicket Resources::readback(Id src,VkDeviceSize bytes,VkDeviceSize offset){
    auto& p=*impl;auto& s=p.slot();auto& g=*p.active;
    const Binding source{src,Use::CopySrc,offset,bytes};
    const auto n=g.resolve(source).bytes;
    auto& host=p.stage(n,true);
    auto id=g.buffer("Readback staging",{host.buffer.handle,0,n,dstUsage},Owner::Readback);
    copyNode(g,source,{id,Use::CopyDst});
    g.task("Host visibility",Kind::Copy,{{id,Use::HostRead}},[](VkCommandBuffer){});
    p.pending.readbackBytes+=n;
    return {p.current,s.downloaded-1,s.generation,host.buffer.identity};
}
std::span<const std::byte> Resources::read(ReadTicket ticket){
    auto& s=impl->checked(ticket.slot);
    auto& host=s.checked(ticket);
    require(s.complete,"Incomplete GPU readback");
    return host.contents();
}
std::optional<std::span<const std::byte>> Resources::tryRead(ReadTicket ticket){
    auto& s=impl->checked(ticket.slot);
    // Validate ownership before polling. A foreign ticket must not trigger
    // retirement of valid leases from another pool sharing this fence.
    auto& host=s.checked(ticket);
    if(!s.complete&&!retire(ticket.slot))return std::nullopt;
    return host.contents();
}
const ResourceStats& Resources::stats()const noexcept{return impl->stats;}
AllocatorStats Resources::allocatorStats()const{
    VmaTotalStatistics total{};
    vmaCalculateStatistics(impl->device.allocator,&total);
    const auto& stats=total.total.statistics;
    return {stats.blockCount,stats.allocationCount,stats.blockBytes,stats.allocationBytes};
}

#include "ImageTransfers.inl"
} // namespace studio::gpu
