#include "RayScene.hpp"
#include "gpu/Device.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <vector>

namespace studio::gpu {
namespace {
void require(bool ok,const char* text){if(!ok)throw std::invalid_argument(text);}
constexpr auto bottom=VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
constexpr auto top=VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
constexpr auto positionsFormat=VK_FORMAT_R32G32B32_SFLOAT;
VkDeviceAddress address(VkDevice device,BufferView buffer){
    VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    info.buffer=buffer.handle;
    auto address=vkGetBufferDeviceAddress(device,&info);
    require(address&&buffer.offset<=UINT64_MAX-address,"Invalid device address");
    return address+buffer.offset;
}
VkDeviceSize alignOffset(VkDeviceAddress base,VkDeviceSize alignment){
    return (alignment-base%alignment)%alignment;
}
}
bool validTransform(const VkTransformMatrixKHR& transform)noexcept{
    for(const auto& row:transform.matrix)for(auto x:row)if(!std::isfinite(x))return false;
    const auto& a=transform.matrix;
    const auto det=a[0][0]*(a[1][1]*a[2][2]-a[1][2]*a[2][1])-
                   a[0][1]*(a[1][0]*a[2][2]-a[1][2]*a[2][0])+
                   a[0][2]*(a[1][0]*a[2][1]-a[1][1]*a[2][0]);
    return std::isfinite(det)&&det!=0;
}
struct RayScene::State {
    // Bound the temporary CPU arrays. Each group also has to fit in the
    // existing allocation for the single largest build or update.
    static constexpr size_t batchLimit=64;
    struct Level {
        RayMesh mesh;
        VkAccelerationStructureKHR handle{};
        VkDeviceSize offset{},bytes{},scratchBytes{},scratchOffset{};
        VkDeviceAddress positions{},indices{};
        uint64_t indexAllocation{};
    };
    struct Packing {
        VkQueryPool queries{};
        VkDeviceSize budget{};
        std::vector<uint32_t> mapping;
        std::vector<VkAccelerationStructureKHR> handles;
    };
    Device& device;
    Resources& pool;
    RayPublication publication;
    ByteRange initialized;
    bool deforming{},immutable{};
    std::unique_ptr<Packing> packing;
    Buffer storage;
    std::vector<Level> meshes;
    RayRecords records{0,0};
    Level scene;
    Resources::Index temporary{},transforms{};
    std::vector<VkAccelerationStructureInstanceKHR> instances,staged;
    VkDeviceSize scratch{1};
    State(Device& d,Resources& p):device(d),pool(p){}
    ~State(){
        if(packing&&packing->queries)vkDestroyQueryPool(device.dev,packing->queries,nullptr);
        auto release=[&](Level& level){
            if(level.handle)device.raySupport->destroy(device.dev,level.handle,nullptr);
        };
        release(scene);
        for(auto& level:meshes)release(level);
    }
    uint32_t count(const Level& level)const{
        if(&level==&scene)return uint32_t(instances.size());
        const auto& m=level.mesh;
        return m.bounds?m.count:(m.indices?m.indices:m.count)/3;
    }
    VkAccelerationStructureBuildGeometryInfoKHR describe(const Level& level,
                                                          VkAccelerationStructureGeometryKHR& geometry)const{
        geometry={VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        if(&level==&scene){
            geometry.geometryType=VK_GEOMETRY_TYPE_INSTANCES_KHR;
            auto& data=geometry.geometry.instances;
            data={VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR};
            data.data.deviceAddress=level.positions;
        }else if(level.mesh.bounds){
            geometry.geometryType=VK_GEOMETRY_TYPE_AABBS_KHR;
            geometry.flags=level.mesh.opaque?VK_GEOMETRY_OPAQUE_BIT_KHR:0;
            auto& data=geometry.geometry.aabbs;
            data={VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR};
            data.data.deviceAddress=level.positions;
            data.stride=level.mesh.stride;
        }else{
            geometry.geometryType=VK_GEOMETRY_TYPE_TRIANGLES_KHR;
            geometry.flags=level.mesh.opaque?VK_GEOMETRY_OPAQUE_BIT_KHR:0;
            auto& data=geometry.geometry.triangles;
            data={VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR};
            data.vertexFormat=positionsFormat;data.vertexStride=level.mesh.stride;
            data.vertexData.deviceAddress=level.positions;data.maxVertex=level.mesh.count-1;
            data.indexType=level.mesh.indices?VK_INDEX_TYPE_UINT32:VK_INDEX_TYPE_NONE_KHR;
            data.indexData.deviceAddress=level.indices;
        }
        VkAccelerationStructureBuildGeometryInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        info.type=&level==&scene?top:bottom;
        info.flags=VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        if(deforming)info.flags|=VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
        if(packing && &level!=&scene)info.flags|=VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
        info.mode=VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        info.geometryCount=1;info.pGeometries=&geometry;
        return info;
    }
    VkDeviceSize size(Level& level,VkDeviceSize offset){
        VkAccelerationStructureGeometryKHR geometry{};
        auto info=describe(level,geometry);
        VkAccelerationStructureBuildSizesInfoKHR result{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        const auto n=count(level);
        device.raySupport->sizes(device.dev,VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,&info,&n,&result);
        const auto bytes=result.accelerationStructureSize;
        require(bytes&&bytes<=UINT64_MAX-255,"Invalid acceleration structure size");
        level.bytes=(&level==&scene)?bytes:(bytes+255)&~VkDeviceSize(255);
        level.offset=offset;
        require(level.bytes<=UINT64_MAX-offset,"Acceleration storage overflow");
        level.scratchBytes=result.buildScratchSize;
        if(deforming)level.scratchBytes=std::max(level.scratchBytes,result.updateScratchSize);
        scratch=std::max(scratch,level.scratchBytes);
        return offset+level.bytes;
    }
    void create(Level& level){
        VkAccelerationStructureCreateInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        info.type=&level==&scene?top:bottom;info.buffer=storage.handle;
        info.offset=level.offset;info.size=level.bytes;
        STUDIO_VK(device.raySupport->create(device.dev,&info,nullptr,&level.handle));
    }
    void allocate(VkDeviceSize bytes,std::span<const uint32_t> mapping){
        storage=device.buffer(bytes,VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR|
                         VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,false,false,BufferSharing::GraphicsCompute);
        initialized={0,storage.bytes};
        publication.contents.generation=storage.identity;
        std::vector<VkDeviceAddress> addresses;
        addresses.reserve(meshes.size());
        for(auto& level:meshes){
            create(level);
            VkAccelerationStructureDeviceAddressInfoKHR reference{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
            reference.accelerationStructure=level.handle;
            const auto base=device.raySupport->address(device.dev,&reference);
            require(base!=0,"Missing BLAS address");
            addresses.push_back(base);
        }
        create(scene);
        for(size_t i=0;i<instances.size();++i)
            instances[i].accelerationStructureReference=addresses[mapping.empty()?0:mapping[i]];
    }
    void record(VkCommandBuffer cmd,std::span<const Level> levels,VkDeviceAddress work,bool update)const{
        std::array<VkAccelerationStructureGeometryKHR,batchLimit> geometries;
        std::array<VkAccelerationStructureBuildGeometryInfoKHR,batchLimit> infos;
        std::array<VkAccelerationStructureBuildRangeInfoKHR,batchLimit> ranges;
        std::array<const VkAccelerationStructureBuildRangeInfoKHR*,batchLimit> pointers;
        for(size_t i=0;i<levels.size();++i){
            const auto& level=levels[i];
            auto& info=infos[i];
            info=describe(level,geometries[i]);
            info.dstAccelerationStructure=level.handle;
            if(update){
                info.mode=VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
                info.srcAccelerationStructure=level.handle;
            }
            info.scratchData.deviceAddress=work+level.scratchOffset;
            ranges[i]={count(level),0,0,0};
            pointers[i]=&ranges[i];
        }
        device.raySupport->build(cmd,uint32_t(levels.size()),infos.data(),pointers.data());
    }
};

RayScene::RayScene(Device& device,Resources& pool,uint32_t vertices,uint32_t stride,
                   std::span<const VkAccelerationStructureInstanceKHR> instances,RayGeometry geometry):
    RayScene(device,pool,std::array{RayMesh{vertices,stride}},instances,{},geometry){}

RayScene::RayScene(Device& device,Resources& pool,std::span<const RayMesh> meshes,
                   std::span<const VkAccelerationStructureInstanceKHR> instances,std::span<const uint32_t> meshIndices,
                   RayGeometry geometry,RayBudget budget):state(std::make_shared<State>(device,pool)){
    require(bool(device.raySupport),"Acceleration structures unavailable");
    auto& s=*state;
    const auto& support=*device.raySupport;
    const auto& limits=support.limits;
    require(!meshes.empty()&&meshes.size()<=UINT32_MAX&&limits.maxGeometryCount,"Missing ray geometry");
    require(!instances.empty()&&instances.size()<=limits.maxInstanceCount&&instances.size()<=UINT32_MAX&&
            ((meshes.size()==1&&meshIndices.empty())||meshIndices.size()==instances.size()),
            "Invalid TLAS instance count");
    for(size_t i=0;i<instances.size();++i){
        const auto& instance=instances[i];
        require(!instance.accelerationStructureReference&&instance.instanceShaderBindingTableRecordOffset<64&&
                !(instance.flags&~VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR)&&
                (meshIndices.empty()||meshIndices[i]<meshes.size())&&validTransform(instance.transform),
                "Invalid query instance");
        auto& bits=meshes[meshIndices.empty()?0:meshIndices[i]].bounds?s.records.bounds:s.records.triangles;
        bits|=uint64_t(1)<<instance.instanceShaderBindingTableRecordOffset;
    }
    VkFormatProperties format{};
    vkGetPhysicalDeviceFormatProperties(device.gpu,positionsFormat,&format);
    require(!s.records.triangles||(format.bufferFeatures&VK_FORMAT_FEATURE_ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR),
            "Triangle positions require float3 acceleration input support");
    s.instances.assign(instances.begin(),instances.end());
    s.deforming=geometry==RayGeometry::Deforming;
    if(geometry==RayGeometry::Compactable){
        require(support.writeProperties&&support.copy,"Acceleration structure compaction unavailable");
        s.packing=std::make_unique<State::Packing>();
        s.packing->budget=budget.storage;
        s.packing->mapping.assign(meshIndices.begin(),meshIndices.end());
    }
    s.meshes.reserve(meshes.size());
    VkDeviceSize offset{};
    for(const auto& m:meshes){
        const auto elements=m.indices?m.indices:m.count;
        if(m.bounds)
            require(!m.indices&&m.count&&m.count<=limits.maxPrimitiveCount&&m.stride>=sizeof(VkAabbPositionsKHR)&&
                    m.stride%8==0,"Invalid AABB stream");
        else require(m.count>=3&&elements&&elements%3==0&&m.stride>=12&&m.stride%4==0&&
                elements/3<=limits.maxPrimitiveCount,"Invalid triangle stream");
        auto& level=s.meshes.emplace_back();
        level.mesh=m;
        offset=s.size(level,offset);
    }
    const auto bytes=s.size(s.scene,offset);
    const auto alignment=limits.minAccelerationStructureScratchOffsetAlignment;
    require(alignment&&s.scratch<=UINT64_MAX-(alignment-1),"Invalid scratch size");
    require(bytes<=budget.storage&&s.scratch<=budget.scratch,"Ray hierarchy exceeds storage or scratch budget");
    s.allocate(bytes,meshIndices);
    if(auto* packing=s.packing.get()){
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType=VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
        info.queryCount=uint32_t(meshes.size());
        STUDIO_VK(vkCreateQueryPool(device.dev,&info,nullptr,&packing->queries));
        packing->handles.reserve(meshes.size());
        for(const auto& level:s.meshes)packing->handles.push_back(level.handle);
    }
    s.temporary=pool.buffer(s.scratch+alignment-1,bufferUsage(Use::BuildScratch),Owner::Transient,"AS scratch");
    s.transforms=pool.buffer(instances.size_bytes()+15,bufferUsage(Use::BuildInput)|VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                             Owner::Slot,"TLAS instances");
}
bool RayScene::busy()const noexcept{return state.use_count()!=1;}
VkDeviceSize RayScene::storageBytes()const noexcept{return state->storage.bytes;}
VkDeviceSize RayScene::scratchBytes()const noexcept{return state->scratch;}
VkDeviceSize RayScene::bottomBytes()const noexcept{return state->scene.offset;}
Producer RayScene::publication()const noexcept{return state->publication.contents;}
RayScene::View RayScene::view()const{
    require(!state->publication.recording&&state->publication.contents.version,"No submitted hierarchy version");
    return View(state);
}
Producer RayScene::View::publication()const noexcept{return scene?scene->publication.contents:Producer{};}
Id RayScene::read(Graph& graph,Resources& consumer)const{return view().read(graph,consumer);}
bool RayScene::View::compatible(RayRecords allowed)const noexcept{
    return scene&&!(scene->records.bounds&~allowed.bounds)&&!(scene->records.triangles&~allowed.triangles);
}
Id RayScene::View::read(Graph& graph,Resources& consumer)const{
    consumer.activeSlot(graph);
    require(scene&&graph.queue().accelerationStructure,"No readable ray hierarchy version");
    const auto& s=*scene;
    const auto& b=s.storage;
    return consumer.acquire({b.handle,0,b.bytes,b.usage,{},b.identity,b.concurrent},s.publication.contents,
                            scene,"Published BLAS and TLAS",s.scene.handle);
}
Id RayScene::build(Graph& graph,Binding positions){return build(graph,std::array{RayStreams{positions,{}}});}
Id RayScene::update(Graph& graph,Binding positions){return update(graph,std::array{RayStreams{positions,{}}});}
Id RayScene::build(Graph& graph,std::span<const RayStreams> input,std::span<const VkTransformMatrixKHR> transforms){
    require(!input.empty(),"Missing BLAS streams");
    return write(graph,input,transforms,false);
}
Id RayScene::update(Graph& graph,std::span<const RayStreams> input,std::span<const VkTransformMatrixKHR> transforms){
    require(!input.empty(),"Missing BLAS streams");
    return write(graph,input,transforms,true);
}
Id RayScene::refit(Graph& graph,std::span<const VkTransformMatrixKHR> transforms){
    require(!transforms.empty(),"Missing TLAS transforms");
    return write(graph,{},transforms,true);
}

std::unique_ptr<RayScene> RayScene::compact(Graph& graph,VkDeviceSize extraBytes)const{
    const auto& s=*state;
    s.pool.activeSlot(graph);
    require(s.packing&&!busy()&&s.publication.contents.version&&
            s.publication.contents.queue.sameQueue(graph.queue()),"Expected a retired compactable build");
    std::vector<VkDeviceSize> sizes(s.meshes.size());
    // Retirement already covered every size query. Never block this thread
    // on a query or consume a previous build's result while a write is live.
    STUDIO_VK(vkGetQueryPoolResults(s.device.dev,s.packing->queries,0,uint32_t(sizes.size()),
        sizes.size()*sizeof(VkDeviceSize),sizes.data(),sizeof(VkDeviceSize),VK_QUERY_RESULT_64_BIT));
    VkDeviceSize bytes=s.scene.bytes;
    for(auto& n:sizes){
        require(n&&n<=UINT64_MAX-255,"Invalid compacted BLAS size");
        n=(n+255)&~VkDeviceSize(255);
        require(n<=UINT64_MAX-bytes,"Compacted acceleration storage overflow");
        bytes+=n;
    }
    if(bytes>=s.storage.bytes||bytes>extraBytes||bytes>s.packing->budget-s.storage.bytes)return {};
    auto dst=std::make_shared<State>(s.device,s.pool);
    dst->immutable=true;
    dst->records=s.records;
    dst->instances=s.instances;
    dst->meshes.resize(sizes.size());
    VkDeviceSize offset{};
    for(size_t i=0;i<sizes.size();++i){
        auto& level=dst->meshes[i];
        level.offset=offset;level.bytes=sizes[i];
        offset+=level.bytes;
    }
    dst->scene.offset=offset;dst->scene.bytes=s.scene.bytes;
    // The TLAS uses new instance references but the same instance count and
    // flags. Reuse the already retired scratch and transform slots.
    dst->temporary=s.temporary;dst->transforms=s.transforms;dst->scratch=s.scratch;
    dst->allocate(bytes,s.packing->mapping);
    auto result=std::unique_ptr<RayScene>(new RayScene(std::move(dst)));
    result->write(graph,{},{},false,this);
    return result;
}

Id RayScene::write(Graph& graph,std::span<const RayStreams> input,std::span<const VkTransformMatrixKHR> matrices,
                   bool update,const RayScene* source){
    auto& s=*state;
    auto& p=s.pool;
    p.activeSlot(graph);
    require(!busy()&&graph.queue().accelerationStructure&&graph.queue().device==s.device.dev,
            "Wrong device or in-flight ray hierarchy");
    require(!s.immutable||source,"Compacted geometry is immutable");
    require(!s.packing||matrices.empty(),"Compactable geometry requires fixed instance transforms");
    require(!update||(s.deforming&&s.publication.contents.version&&s.publication.contents.queue.sameQueue(graph.queue())),
            "Update requires a completed deforming hierarchy on this queue");
    require(input.empty()||input.size()==s.meshes.size(),"Mismatched BLAS streams");
    auto read=[&](Binding b,VkDeviceSize bytes){
        require(b.use==Use::BuildInput,"Expected ray build input");
        const auto stream=graph.resolve(b);
        require(stream.bytes>=bytes,"Ray input stream too short");
        auto base=address(s.device.dev,stream);
        require(!(base%4),"Misaligned ray input");
        return base;
    };
    for(size_t i=0;i<input.size();++i){
        const auto& source=input[i];
        auto& level=s.meshes[i];
        const auto& m=level.mesh;
        require(bool(source.indices)==bool(m.indices),"Indexed triangle shape mismatch");
        level.positions=read(source.positions,(m.count-1ull)*m.stride+(m.bounds?24:12));
        require(!m.bounds||level.positions%8==0,"Misaligned AABB stream");
        if(source.indices){
            const auto indices=read(*source.indices,m.indices*4ull);
            const auto generation=graph.resolve(*source.indices).identity;
            require(!s.publication.contents.version||
                    (level.indexAllocation==generation&&level.indices==indices),
                    "Changed index range requires a replacement hierarchy");
            level.indices=indices;
            level.indexAllocation=generation;
        }
    }
    if(!matrices.empty()){
        require(matrices.size()==s.instances.size(),"Mismatched TLAS transforms");
        s.staged=s.instances;
        for(size_t i=0;i<matrices.size();++i){
            require(validTransform(matrices[i]),"Invalid TLAS transform");
            s.staged[i].transform=matrices[i];
        }
    }
    Binding work{p.bind(s.temporary),Use::BuildScratch};
    auto scratch=address(s.device.dev,graph.resolve(work));
    work.offset=alignOffset(scratch,s.device.raySupport->limits.minAccelerationStructureScratchOffsetAlignment);
    work.bytes=s.scratch;scratch+=work.offset;
    Binding transforms{p.bind(s.transforms),Use::BuildInput};
    auto table=address(s.device.dev,graph.resolve(transforms));
    const auto bytes=std::as_bytes(std::span(matrices.empty()?s.instances:s.staged));
    transforms.offset=alignOffset(table,16);transforms.bytes=bytes.size();s.scene.positions=table+transforms.offset;
    p.upload(transforms.resource,bytes,transforms.offset);
    const auto& b=s.storage;
    BufferView storage{b.handle,0,b.bytes,b.usage,{},b.identity,b.concurrent};
    if(update)storage.initialized=std::span(&s.initialized,1);
    const auto id=p.acquire(storage,{},state,"BLAS and TLAS",s.scene.handle);
    // Within one command builds are unordered. Pack disjoint scratch
    // slices, in mesh order, and let the graph order reuse between batches.
    const auto write=update?Use::UpdateAS:Use::BuildAS;
    const auto alignment=s.device.raySupport->limits.minAccelerationStructureScratchOffsetAlignment;
    std::array<Binding,2*State::batchLimit+2> uses;
    for(size_t first=0;first<input.size();){
        size_t next=first,n=0;
        VkDeviceSize used=0;
        while(next<input.size()&&next-first<State::batchLimit){
            auto& level=s.meshes[next];
            const auto pad=alignOffset(used,alignment);
            if(pad>s.scratch-used||level.scratchBytes>s.scratch-used-pad)break;
            // Devices that need no scratch still get a valid base address.
            level.scratchOffset=level.scratchBytes?used+pad:0;
            used+=pad+level.scratchBytes;
            const auto& source=input[next++];
            uses[n++]=source.positions;
            if(source.indices)uses[n++]=*source.indices;
        }
        require(next!=first,"BLAS does not fit scratch allocation");
        // Consecutive BLAS storage includes only their own alignment tails.
        auto levels=std::span(s.meshes).subspan(first,next-first);
        const auto start=levels.front().offset;
        uses[n++]={id,write,start,levels.back().offset+levels.back().bytes-start};
        uses[n++]=work;
        graph.task(update?"Update BLAS":"Build BLAS",Kind::Build,std::span(uses).first(n),
            [scene=&s,levels,scratch,update](VkCommandBuffer cmd){scene->record(cmd,levels,scratch,update);});
        first=next;
    }
    if(source){
        auto src=source->read(graph,p);
        graph.task("Compact BLAS",Kind::Build,
            {{src,Use::ReadAS,0,source->bottomBytes()},{id,Use::BuildAS,0,s.scene.offset}},
            [from=source->state.get(),to=&s](VkCommandBuffer cmd){
                VkCopyAccelerationStructureInfoKHR copy{VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR};
                copy.mode=VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
                for(size_t i=0;i<to->meshes.size();++i){
                    copy.src=from->meshes[i].handle;copy.dst=to->meshes[i].handle;
                    to->device.raySupport->copy(cmd,&copy);
                }
            });
    }else if(s.packing){
        graph.task("Query compact BLAS sizes",Kind::Build,{{id,Use::ReadAS,0,s.scene.offset}},
            [from=&s](VkCommandBuffer cmd){
                const auto& q=*from->packing;
                const auto count=uint32_t(q.handles.size());
                vkCmdResetQueryPool(cmd,q.queries,0,count);
                from->device.raySupport->writeProperties(cmd,count,q.handles.data(),
                    VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR,q.queries,0);
            });
    }
    graph.task(update?"Update TLAS":"Build TLAS",Kind::Build,
        {transforms,{id,Use::ReadAS,0,s.scene.offset},{id,write,s.scene.offset},work},
        [scene=&s,scratch,update](VkCommandBuffer cmd){scene->record(cmd,{&scene->scene,1},scratch,update);});
    p.publish(s.publication);
    return id;
}
}
