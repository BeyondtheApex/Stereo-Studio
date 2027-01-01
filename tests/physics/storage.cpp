#include "Device.hpp"
#include "Download.hpp"
#include "ReadScene.hpp"
#include "bridge/PhysicsDevice.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <latch>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

using namespace studio_test;
namespace {
using studio::bridge::physicsStorage;

struct Allocator {
    VmaAllocator value{};
    gpu::MappedPool mappedPool;
    std::atomic_uint32_t allocations{},frees{};
    VmaDeviceMemoryCallbacks callbacks{
        [](VmaAllocator,uint32_t,VkDeviceMemory,VkDeviceSize,void* user){
            ++static_cast<Allocator*>(user)->allocations;
        },
        [](VmaAllocator,uint32_t,VkDeviceMemory,VkDeviceSize,void* user){
            ++static_cast<Allocator*>(user)->frees;
        },this};
    explicit Allocator(const PhysicsDevice& d){
        VmaAllocatorCreateInfo info{};
        info.pDeviceMemoryCallbacks=&callbacks;
        info.instance=d.instance;info.device=d.device;
        info.physicalDevice=d.physicalDevice;info.vulkanApiVersion=d.apiVersion;
        vk(vmaCreateAllocator(&info,&value),"create shared allocator");
        mappedPool.init(value);
    }
    ~Allocator(){if(value){mappedPool.reset();vmaDestroyAllocator(value);}}
    void retire(){
        check(!stats().allocationCount,"Mapped allocation still held");
        mappedPool.reset();
        vmaDestroyAllocator(value);
        value={};
        check(allocations==frees,"Mapped block survived allocator shutdown");
    }
    VmaStatistics stats(VmaStatistics* cached=nullptr)const{
        VmaTotalStatistics result{};
        vmaCalculateStatistics(value,&result);
        if(cached){
            *cached={};
            const VkPhysicalDeviceMemoryProperties* props{};
            vmaGetMemoryProperties(value,&props);
            for(uint32_t i=0;i<props->memoryTypeCount;++i){
                if(!(props->memoryTypes[i].propertyFlags&VK_MEMORY_PROPERTY_HOST_CACHED_BIT))continue;
                const auto& row=result.memoryType[i].statistics;
                cached->allocationBytes+=row.allocationBytes;
                cached->blockBytes+=row.blockBytes;
                cached->blockCount+=row.blockCount;
            }
        }
        return result.total.statistics;
    }
};

enum class Fault { None, Alignment, Bound, Unmapped };
struct Consumer {
    PhysicsDevice::Storage storage;
    Fault fault{};
    // Negative control for host-cached requests only. Keep the SDK, VMA
    // instance, device-only path, release callback and validation identical.
    VmaAllocator ordinary{};
    VkResult bind(VkBuffer buffer,const VkMemoryRequirements& req,bool host,
                  void*& token,void*& mapping) noexcept {
        if(!ordinary||!host)return storage.bind(storage.user,buffer,req,host,token,mapping);
        VmaAllocationCreateInfo request{};
        request.flags=VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocation allocation{};
        VmaAllocationInfo info{};
        const auto status=vmaAllocateMemory(ordinary,&req,&request,&allocation,&info);
        if(status!=VK_SUCCESS)return status;
        token=allocation;
        mapping=info.pMappedData;
        if(!mapping)return VK_ERROR_MEMORY_MAP_FAILED;
        return vmaBindBufferMemory(ordinary,allocation,buffer);
    }
    std::atomic_uint32_t binds{},releases{},mapped{},unaligned{},bad{};
    std::atomic_bool injected{};
    PhysicsDevice::Storage hooks(){
        return {this,
            [](void* user,VkBuffer buffer,const VkMemoryRequirements& requirements,bool host,
               void*& token,void*& mapping) noexcept {
                auto& self=*static_cast<Consumer*>(user);
                if(!std::has_single_bit(requirements.memoryTypeBits)||
                   (host && requirements.alignment<16))++self.bad;
                auto r=self.bind(buffer,requirements,host,token,mapping);
                if(token)++self.binds;
                if(r!=VK_SUCCESS)return r;
                if(!token||bool(mapping)!=host)++self.bad;
                if(host){
                    ++self.mapped;
                    if(reinterpret_cast<uintptr_t>(mapping)&15)++self.unaligned;
                    // The allocator owns the actual mapping. The SDK must
                    // reject a broken view before any CPU packet access.
                    if(self.fault!=Fault::None&&!self.injected.exchange(true)){
                        if(self.fault==Fault::Bound)return VK_ERROR_OUT_OF_DEVICE_MEMORY;
                        if(self.fault==Fault::Unmapped)mapping=nullptr;
                        else mapping=static_cast<char*>(mapping)+8;
                    }
                }
                return r;
            },
            [](void* user,void* token) noexcept {
                auto& self=*static_cast<Consumer*>(user);
                ++self.releases;
                self.storage.release(self.storage.user,token);
            }};
    }
    void retired(const Allocator& allocator)const{
        check(!bad&&!unaligned,"Lost a memory-type, mapping or alignment requirement");
        check(binds&&binds==releases&&allocator.stats().allocationCount==0,"Lost allocation token");
    }
};

// Keep diagnostic reads outside the solver step. SDK counters are cumulative
// so a partial timestamp range cannot silently disappear from a percentile.
void profile(const char* mode,uint64_t tick,const PhysicsMetrics& metrics,const VmaStatistics& pool,
             const VmaStatistics& cached){
    uint64_t privateBytes{};
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX sample{};
    sample.cb=sizeof(sample);
    check(K32GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&sample),
                                  sizeof(sample))!=0,"Missing process memory sample");
    privateBytes=sample.PrivateUsage;
#endif
    std::printf("growth_profile mode=%s tick=%llu submits=%llu timed=%llu gpu_ns=%llu wait_ns=%llu "
                "private_bytes=%llu logical=%llu reserved=%llu cached=%llu cached_reserved=%llu cached_blocks=%u\n",
                mode,tick,metrics.sdkSubmissions,
                metrics.timedSdkSubmissions,metrics.sdkGpuNanoseconds,metrics.sdkWaitNanoseconds,privateBytes,
                pool.allocationBytes,pool.blockBytes,cached.allocationBytes,cached.blockBytes,cached.blockCount);
}

// Reproduce the 91 mm R48 free-fall grid with real shared allocations.
// Include later contact-buffer growth and independent FEM/PBD activation.
void growth(const PhysicsDevice& original,const PhysicsSdk& sdk,bool pad,bool fluid,bool extended,bool ordinary){
    const bool rigid=!pad&&!fluid;
    const char* label=rigid?"rigid":pad&&fluid?"both":pad?"pad":"fluid";
    auto device=original;
    Allocator allocator(device);
    Consumer owner{physicsStorage(allocator.mappedPool)};
    if(ordinary)owner.ordinary=allocator.value;
    device.storage=owner.hooks();
    PhysicsConfig config;
    config.enableProfiling=true;
    config.enablePad=pad;
    config.enableFluid=fluid;
    std::vector<uint32_t> ids;
    if(rigid)ids=readScene(config,4097);
    else addScaleBodies(config,256);
    auto reversed=ids;
    std::ranges::reverse(reversed);
    {
        SimulationStream stream(sdk,device,config,{.singleReaders=2});
        VmaStatistics cached{};
        const auto initial=allocator.stats(&cached);
        profile(label,0,stream.solver().metrics(),initial,cached);
        check(initial.allocationCount&&owner.mapped,"No shared solver storage");
        uint64_t peakLogical=initial.allocationBytes,peakReserved=initial.blockBytes;
        const auto firstBinds=owner.binds.load();
        const auto initialBlocks=allocator.allocations.load(),initialFrees=allocator.frees.load();
        PhysicsRead retained;
        uint64_t heldDigest{};
        const uint64_t steps=extended?960:74;
        Download read(device,128u<<10);
        std::vector<uint32_t> heldPose;
        std::vector<P4> heldShape;
        if(extended)read.init();
        for(uint64_t tick=1;tick<=steps;++tick){
            const auto binds=owner.binds.load();
            const auto allocated=allocator.allocations.load(),freed=allocator.frees.load();
            PhysicsInput command{.target=config.handStart,.effectiveTick=tick};
            auto result=stream.step(command,ids);
            auto current=stream.latest();
            check(result.status==PhysicsCommitStatus::Published&&current&&current->state.tick==tick,
                  "Shared solver missed a step");
            const auto& shape=current->state.dynamics;
            check((shape.pad.buffer!=VK_NULL_HANDLE)==pad&&(shape.fluid.buffer!=VK_NULL_HANDLE)==fluid,
                  "Wrong activated channels");
            if(tick==1){
                retained=current;
                heldDigest=stateDigest(*retained,reversed);
                if(extended){
                    heldPose=read.get(retained->state.gpu);
                    if(!rigid)heldShape=read.get(shape);
                }
            }
            if(extended){
                check(current->owns(current->state)&&current->state.gpu.bodyCount==config.bodies.size(),
                      "Current publication lost the expected body layout");
                check(shape.pad.range==VkDeviceSize(shape.padColumns)*shape.padRows*sizeof(P4)&&
                      shape.fluid.range==VkDeviceSize(shape.fluidCount)*sizeof(P4),
                      "Dynamic buffer no longer matches its live count");
                if(tick%120==0){
                    const auto moving=read.get(current->state.gpu);
                    check(moving!=heldPose&&moving.at(14)==0&&read.get(retained->state.gpu)==heldPose,
                          "A late reader observed reused poses or an invalid status");
                    if(!rigid){
                        const auto unchanged=read.get(retained->state.dynamics);
                        const auto points=read.get(shape);
                        check(unchanged.size()==heldShape.size()&&!std::memcmp(heldShape.data(),unchanged.data(),
                              heldShape.size()*sizeof(P4)),"A late reader observed reused FEM or particle storage");
                        for(const auto& v:points)check(std::isfinite(v.x)&&std::isfinite(v.y)&&
                              std::isfinite(v.z)&&std::isfinite(v.w),"Non-finite dynamic vertex");
                    }
                    std::printf("held_read mode=%s tick=%llu pose=%zu pad=%u fluid=%u\n",
                                label,tick,moving.size()*sizeof(uint32_t),shape.padColumns*shape.padRows,shape.fluidCount);
                }
            }
            const auto after=allocator.stats(&cached);
            profile(label,tick,stream.solver().metrics(),after,cached);
            peakLogical=std::max<uint64_t>(peakLogical,after.allocationBytes);
            peakReserved=std::max<uint64_t>(peakReserved,after.blockBytes);
            const auto delta=owner.binds.load()-binds;
            if(delta||allocator.allocations.load()!=allocated||allocator.frees.load()!=freed||tick==50||tick==66)
                std::printf("growth_step mode=%s tick=%llu binds=%u alloc=%u free=%u logical=%llu reserved=%llu\n",
                    label,tick,delta,allocator.allocations.load()-allocated,allocator.frees.load()-freed,
                    after.allocationBytes,after.blockBytes);
            if(rigid&&tick>=11&&tick<=42)
                std::printf("pooled_snapshot tick=%llu sequence=%llu digest=%llu\n",
                            tick,current->sequence,stateDigest(*current,reversed));
        }
        const auto stats=stream.solver().metrics();
        check(!stats.errors&&!stats.warnings&&stats.steps==steps&&stats.sdkSubmissions&&
              retained->state.tick==1&&stateDigest(*retained,reversed)==heldDigest,
              "Shared solver changed a retained read or reported a diagnostic");
        std::printf("growth mode=%s ticks=%llu binds=%u alloc=%u free=%u initial=%llu logical=%llu reserved=%llu "
                    "peak_device=%llu submissions=%llu\n",label,stats.steps,owner.binds.load()-firstBinds,
                    allocator.allocations.load()-initialBlocks,allocator.frees.load()-initialFrees,
                    initial.allocationBytes,peakLogical,peakReserved,stats.sdkPeakDeviceBytes,stats.sdkSubmissions);
    }
    owner.retired(allocator);
    VmaStatistics cached{};
    const auto released=allocator.stats(&cached);
    std::printf("mapped_retired mode=%s reserved=%llu cached_reserved=%llu cached_blocks=%u\n",
                label,released.blockBytes,cached.blockBytes,cached.blockCount);
    allocator.retire();
}
void growth(bool extended,bool ordinary){
    TestDevice d;
    d.init(true,VK_API_VERSION_1_4,true,true);
    PhysicsSdk sdk;
    growth(d.borrowed,sdk,false,false,extended,ordinary);
    growth(d.borrowed,sdk,true,false,extended,ordinary);
    growth(d.borrowed,sdk,false,true,extended,ordinary);
    growth(d.borrowed,sdk,true,true,extended,ordinary);
}

void mappedRanges(const PhysicsDevice& device,uint32_t type){
    constexpr VkDeviceSize packet=(4u<<20)+16, padding=gpu::MappedPool::reserveBytes;
    const auto bits=1u<<type;
    for(VkDeviceSize bytes:{padding-16,padding,padding+16}){
        Allocator owner(device);
        auto& pool=owner.mappedPool;
        VmaAllocation first{},next{};
        VmaAllocationInfo a{},b{};
        vk(pool.allocate({packet,16,bits},first,a),"reserve mapped range");
        vk(pool.allocate({bytes,16,bits},next,b),"fill mapped range");
        check(a.pMappedData&&b.pMappedData&&a.memoryType==type&&b.memoryType==type&&
              ((bytes<=padding)==(a.deviceMemory==b.deviceMemory)),
              "Mapped range crossed the compact boundary");
        owner.mappedPool.release(next);
        owner.mappedPool.release(first);
        owner.retire();
    }

    constexpr VkDeviceSize limit=8u<<20;
    for(VkDeviceSize bytes:{limit-16,limit,limit+16}){
        Allocator owner(device);
        auto& pool=owner.mappedPool;
        VmaAllocation first{};
        VmaAllocationInfo info{};
        const VkMemoryRequirements req{bytes,16,bits};
        vk(pool.allocate(req,first,info),"large mapped range");
        const auto committed=owner.stats().blockBytes;
        if(bytes<=limit)check(committed==bytes+padding,"Unexpected compact block capacity");
        else{
            Allocator ordinary(device);
            VmaAllocationCreateInfo mapped{};
            mapped.flags=VMA_ALLOCATION_CREATE_MAPPED_BIT;
            VmaAllocation other{};
            vk(vmaAllocateMemory(ordinary.value,&req,&mapped,&other,nullptr),"ordinary mapped range");
            check(ordinary.stats().blockBytes==committed,"Large first request bypassed VMA");
            vmaFreeMemory(ordinary.value,other);
            ordinary.retire();
        }
        pool.release(first);
        owner.retire();
    }

    // Race creation on a fresh allocator. Keep all allocations alive through
    // the overlap check, then return every token before dropping the pools.
    Allocator owner(device);
    constexpr size_t workers=4,requests=4,n=workers*requests;
    std::array<VmaAllocation,n> tokens{};
    std::array<VmaAllocationInfo,n> views{};
    std::array<VkResult,n> results{};
    std::latch start{1};
    std::array<std::jthread,workers> threads;
    try{
        for(size_t w=0;w<workers;++w)threads[w]=std::jthread([&,w]{
            start.wait();
            for(size_t i=w;i<n;i+=workers)
                results[i]=owner.mappedPool.allocate({padding,16,bits},tokens[i],views[i]);
        });
    }catch(...){start.count_down();throw;}
    start.count_down();
    for(auto& task:threads)task.join();
    for(size_t i=0;i<n;++i){
        vk(results[i],"concurrent mapped allocation");
        const auto& a=views[i];
        check(a.pMappedData&&a.memoryType==type&&a.size==padding,"Lost concurrent mapping");
        for(size_t j=0;j<i;++j){
            const auto& b=views[j];
            check(a.deviceMemory!=b.deviceMemory||a.offset+a.size<=b.offset||b.offset+b.size<=a.offset,
                  "Concurrent mappings overlap");
        }
    }
    auto* held=static_cast<uint8_t*>(views.front().pMappedData);
    *held=0x5a;
    for(size_t w=0;w<workers;++w)threads[w]=std::jthread([&,w]{
        for(size_t i=1+w;i<n;i+=workers)owner.mappedPool.release(tokens[i]);
    });
    for(auto& task:threads)task.join();
    check(owner.stats().allocationCount==1&&*held==0x5a,"Early mapped-pool retirement");
    owner.mappedPool.release(tokens.front());
    VmaStatistics idle{};
    owner.stats(&idle);
    check(!idle.blockCount&&!idle.blockBytes,"Concurrent burst retained an empty mapped pool");
    owner.retire();
}

struct MappedWorkload {
    unsigned bodies,slots,channels;
};
struct MappedStats {
    uint64_t used{},cached{},other{},reserved{},binds{},submits{},digest{};
};

auto mappedScene(const PhysicsDevice& original,const PhysicsSdk& sdk,MappedWorkload spec,size_t ticks,bool ordinary){
    auto device=original;
    Allocator allocator(device);
    Consumer owner{physicsStorage(allocator.mappedPool)};
    if(ordinary)owner.ordinary=allocator.value;
    device.storage=owner.hooks();
    PhysicsConfig config;
    config.enableProfiling=true;
    config.enablePad=(spec.channels&1)!=0;
    config.enableFluid=(spec.channels&2)!=0;
    const auto ids=readScene(config,spec.bodies);
    std::printf("mapped_case bodies=%u slots=%u channels=%u ordinary=%u\n",
                spec.bodies,spec.slots,spec.channels,unsigned(ordinary));
    std::vector<MappedStats> states(ticks+1);
    {
        SimulationStream stream(sdk,device,config,{.singleReaders=spec.slots-2});
        for(size_t tick=0;tick<states.size();++tick){
            uint64_t digest{};
            if(tick){
                auto outcome=stream.step({.target=config.handStart,.effectiveTick=tick},ids);
                const auto latest=stream.latest();
                check(outcome.status==PhysicsCommitStatus::Published&&latest&&latest->state.tick==tick&&
                      latest->state.gpu.slot<spec.slots,"Missing mapped test publication");
                const auto& shape=latest->state.dynamics;
                check(bool(shape.pad.buffer)==config.enablePad&&bool(shape.fluid.buffer)==config.enableFluid,
                      "Wrong mapped test channels");
                digest=stateDigest(*latest,ids);
            }
            VmaStatistics cached{};
            const auto all=allocator.stats(&cached);
            const auto metrics=stream.solver().metrics();
            check(!metrics.errors&&!metrics.warnings&&metrics.steps==tick,"Mapped test solver diagnostic");
            states[tick]={all.allocationBytes,cached.allocationBytes,all.blockBytes-cached.blockBytes,
                cached.blockBytes,owner.binds.load(),metrics.sdkSubmissions,digest};
            const auto& row=states[tick];
            std::printf("mapped_tick tick=%zu used=%llu cached=%llu other=%llu reserved=%llu "
                        "binds=%llu submits=%llu digest=%llu\n",
                        tick,row.used,row.cached,row.other,row.reserved,row.binds,row.submits,row.digest);
        }
    }
    owner.retired(allocator);
    VmaStatistics idle{};
    allocator.stats(&idle);
    std::printf("mapped_end cached=%llu blocks=%u\n",idle.blockBytes,idle.blockCount);
    allocator.retire();
    return states;
}

void mappingMatrix(bool extended){
    TestDevice device;
    device.init(true,VK_API_VERSION_1_4,true,true);
    PhysicsSdk sdk;
    constexpr MappedWorkload cases[]{
        {65,64,0},{257,2,0},{513,3,0},{769,4,0},{801,8,0},{833,2,0},{1025,3,0},
        {2049,4,0},{4097,2,0},{4097,4,0},{4097,8,0},
        {257,2,1},{257,3,2},{257,4,3},{1025,8,1},{1025,4,2},{1025,2,3},{2049,4,3},{4097,2,3}};
    constexpr MappedWorkload longCases[]{{1025,3,0},{2049,8,0},{4097,2,3}};
    using Cases=std::span<const MappedWorkload>;
    const auto sweep=extended?Cases(longCases):Cases(cases);
    const size_t ticks=extended?960:74;
    for(const auto& scene:sweep){
        const auto before=mappedScene(device.borrowed,sdk,scene,ticks,true);
        const auto after=mappedScene(device.borrowed,sdk,scene,ticks,false);
        for(size_t tick=0;tick<before.size();++tick){
            const auto& a=before[tick];
            const auto& b=after[tick];
            check(a.used==b.used&&a.cached==b.cached&&a.other==b.other&&a.binds==b.binds&&
                  a.submits==b.submits&&a.digest==b.digest,"Mapped policy changed work or trajectory");
            check(b.reserved<=a.reserved,"Mapped policy increased cached reservations");
        }
    }
}

void mappingPolicy(const PhysicsDevice& d){
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(d.physicalDevice,&memory);
    constexpr auto visible=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const auto type=[&]{
        auto chosen=memory.memoryTypeCount;
        for(uint32_t i=0;i<memory.memoryTypeCount;++i){
            const auto flags=memory.memoryTypes[i].propertyFlags;
            if((flags&visible)!=visible)continue;
            chosen=i;
            if(flags&VK_MEMORY_PROPERTY_HOST_CACHED_BIT)break;
        }
        return chosen;
    }();
    check(type<memory.memoryTypeCount,"Missing coherent host memory");
    const bool cached=memory.memoryTypes[type].propertyFlags&VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    if(cached)mappedRanges(d,type);
    constexpr VkDeviceSize small=4096,large=(4u<<20)+16;
    const VkMemoryRequirements record{small,16,1u<<type},packet{large,16,1u<<type};
    Allocator allocator(d);
    auto& pool=allocator.mappedPool;
    VmaAllocation a{},b{},c{};
    VmaAllocationInfo first{},second{},big{};
    const auto invalid=[&](VkMemoryRequirements needs){
        check(pool.allocate(needs,a,first)==VK_ERROR_FEATURE_NOT_PRESENT&&!a,
              "Invalid mapped memory request was accepted");
    };
    invalid({});
    invalid({small,16,0});
    invalid({small,16,3});
    invalid({small,3,1u<<type});
    if(memory.memoryTypeCount<VK_MAX_MEMORY_TYPES)invalid({small,16,1u<<memory.memoryTypeCount});
    vk(pool.allocate(packet,c,big),"large host packet");
    vk(pool.allocate(record,a,first),"first host record");
    vk(pool.allocate(record,b,second),"second host record");
    check(first.pMappedData&&second.pMappedData&&first.deviceMemory==second.deviceMemory&&
          (first.offset+small<=second.offset||second.offset+small<=first.offset)&&
          allocator.allocations==1,"Host record sharing changed");
    const auto stats=allocator.stats();
    check(big.pMappedData&&big.memoryType==type,"Lost coherent mapping");
    if(cached)check(stats.blockBytes<=large+gpu::MappedPool::reserveBytes&&allocator.allocations==1,
                    "Mapped readbacks committed an oversized block");
    if(cached){
        // Once the compact block fills, repeated growth must share a managed
        // allocator, not produce a dedicated allocation for each new record.
        VmaAllocation reservation{},sibling{};
        VmaAllocationInfo one{},two{};
        const VkMemoryRequirements growth{1u<<20,16,1u<<type};
        vk(pool.allocate(growth,reservation,one),"managed growth");
        vk(pool.allocate(growth,sibling,two),"managed growth reuse");
        check(allocator.allocations==2&&one.deviceMemory==two.deviceMemory&&one.deviceMemory!=big.deviceMemory,
              "Dynamic readbacks bypassed allocator reuse");
        pool.release(sibling);
        pool.release(reservation);
    }
    for(auto handle:{a,b,c})pool.release(handle);

    // Seed the default pool outside the bridge, then borrow its spare range.
    VmaAllocationCreateInfo request{};
    request.flags=VMA_ALLOCATION_CREATE_MAPPED_BIT;
    vk(vmaAllocateMemory(allocator.value,&record,&request,&a,&first),"seed shared host range");
    const auto previous=allocator.allocations.load();
    vk(pool.allocate(record,b,second),"reuse shared host range");
    check(allocator.allocations==previous&&first.deviceMemory==second.deviceMemory&&first.offset!=second.offset,
          "Mapped readback ignored existing allocator capacity");
    pool.release(b);
    pool.release(a);
    check(!allocator.stats().allocationCount,"Mapped pool lost a release");
    std::printf("mapped_storage type=%u cached=%u committed=%llu logical=%llu reused=1\n",type,
        unsigned(cached),static_cast<unsigned long long>(stats.blockBytes),
        static_cast<unsigned long long>(stats.allocationBytes));
}

void verify(Fault fault){
    TestDevice device;
    device.init(true,VK_API_VERSION_1_4,true,true);
    auto d=device.borrowed;
    if(fault==Fault::None)mappingPolicy(d);
    Allocator allocator(d);
    Consumer owner{physicsStorage(allocator.mappedPool),fault};
    d.storage=owner.hooks();
    PhysicsConfig cfg;
    cfg.enableProfiling=true;
    cfg.enableHand=false;
    addScaleBodies(cfg,31);
    if(fault!=Fault::None){
        bool rejected=false;
        try{Physics invalid(d,cfg);}
        catch(const std::exception&){rejected=true;}
        check(owner.injected&&rejected,"Allocator error was silently accepted");
        owner.retired(allocator);
        return;
    }
    {
        Physics a(d,cfg);
        auto initial=allocator.stats();
        check(initial.allocationCount&&owner.mapped,"Did not use the shared pool");
        std::vector<RigidState> states;
        for(unsigned pass=0;pass!=2;++pass){
            if(pass)a.reset(cfg);
            for(unsigned i=0;i!=12;++i){
                const auto current=a.step({.frameSlot=i%cfg.frameSlots});
                check(current.tick==i+1,"Tick lost during allocator reuse");
                auto body=a.bodyState(7);
                check(body&&std::isfinite(body->position.y),"Missing position from shared allocation");
                if(!pass)states.push_back(*body);
                else check(states[i].position==body->position&&states[i].rotation==body->rotation,
                           "Typed suballocation changed solver output");
            }
            check(!a.metrics().errors,"Solver diagnostics after reuse");
        }
        auto active=allocator.stats();
        {
            Physics other(a,cfg);
            check(allocator.stats().allocationCount>active.allocationCount,"Sibling owns no independent buffers");
            other.step({});
        }
        check(allocator.stats().allocationCount==active.allocationCount,"Sibling leaked memory into first world");
        check(a.step({}).tick==13,"Sibling damaged original world");
        std::printf("pooled_storage binds=%u mapped=%u allocations=%u blocks=%u logical=%llu reserved=%llu\n",
            owner.binds.load(),owner.mapped.load(),active.allocationCount,active.blockCount,
            static_cast<unsigned long long>(active.allocationBytes),static_cast<unsigned long long>(active.blockBytes));
    }
    owner.retired(allocator);
}

}

int main(int argc,char** argv){
    try{
        const std::string mode=argc==2?argv[1]:"";
        if(mode.empty())verify(Fault::None);
        else if(mode=="growth"||mode=="endurance")growth(mode=="endurance",false);
        else if(mode=="default-growth"||mode=="default-endurance")growth(mode=="default-endurance",true);
        else if(mode=="matrix"||mode=="matrix-endurance")mappingMatrix(mode=="matrix-endurance");
        else if(mode=="alignment")verify(Fault::Alignment);
        else if(mode=="bound")verify(Fault::Bound);
        else if(mode=="unmapped")verify(Fault::Unmapped);
        else check(false,"Unknown fault");
        check(!validationErrors&&!validationWarnings,"Vulkan diagnostics in storage test");
        return 0;
    }catch(const std::exception& e){
        std::fprintf(stderr,"storage: %s\n",e.what());
        return 1;
    }
}
