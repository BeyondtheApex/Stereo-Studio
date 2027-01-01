#include "Draw.hpp"
#include "gpu/graph/Resources.hpp"
#include <algorithm>
#include <stdexcept>

namespace studio::gpu::compute {
namespace {
using U=std::uint32_t;
constexpr U drawCode[]{
#include "validateDraw.inc"
};
constexpr U indexCode[]{
#include "validateIndices.inc"
};
constexpr U countCode[]{
#include "validateCount.inc"
};
constexpr U countedCode[]{
#include "validateDrawCounted.inc"
};
constexpr std::array commandUses{Use::StorageRead,Use::StorageWrite};
constexpr std::array countedUses{Use::StorageRead,Use::StorageWrite,Use::StorageRead};
constexpr std::array indexUses{Use::StorageRead,Use::StorageUpdate};
constexpr U width=64,pitch=24;
using Settings=std::array<U,8>;
static_assert(sizeof(VkDrawIndirectCommand)==16&&sizeof(VkDrawIndexedIndirectCommand)==20);

void require(bool condition,const char* message){
    if(!condition)throw std::invalid_argument(message);
}
U ceilDiv(U n,U d){return n/d+U(n%d!=0);}
Binding asRead(Binding b){b.use=Use::StorageRead;return b;}
Binding asUpdate(Binding b){b.use=Use::StorageUpdate;return b;}
VkDeviceSize commandSpan(U maximum,U stride,bool indexed){
    return VkDeviceSize(maximum-1)*stride+(indexed?20u:16u);
}
VkBuffer destination(const Graph& graph,Binding binding,VkDeviceSize bytes){
    require(binding.use==Use::StorageWrite,"expected draw validation output");
    const auto view=graph.resolve(binding);
    require(!view.offset&&view.bytes==bytes&&graph.resource(binding.resource).buffer.bytes==bytes,
            "expected a dedicated checked buffer of the exact size");
    require((view.usage&VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT)!=0,"missing checked indirect usage");
    return view.handle;
}
} // namespace

DrawValidator::DrawValidator(VkDevice device,const VkPhysicalDeviceLimits& limits,VkPipelineCache cache):
    DrawValidator(device,limits,DrawFeatures{},cache){}

DrawValidator::DrawValidator(VkDevice device,const VkPhysicalDeviceLimits& capabilities,
                             DrawFeatures enabled,VkPipelineCache cache):
    commands(device,capabilities,Module{drawCode,"validateDraw",{width,1,1},commandUses,sizeof(Settings)},cache),
    indices(device,capabilities,Module{indexCode,"validateIndices",{width,1,1},indexUses,sizeof(Settings)},cache),
    limits(capabilities),features(enabled){
    if(enabled.drawIndirectCount){
        checkCount.emplace(device,limits,Module{countCode,"validateCount",{1,1,1},commandUses,sizeof(Settings)},cache);
        counted.emplace(device,limits,Module{countedCode,"validateDrawCounted",{width,1,1},countedUses,sizeof(Settings)},cache);
    }
}

struct DrawGuard::Data {
    Dispatch commands;
    std::optional<Dispatch> indices,checkCount;
    std::array<Binding,5> fields{};
    U maximum{};
};

DrawGuard::DrawGuard(const DrawValidator& validator,const Graph& graph,Binding source,
                     Binding checked,DrawLimits bounds,std::optional<Binding> indices,DrawBatch batch){
    require(bounds.vertexCapacity&&bounds.maxInstances,"draw limits must be positive");
    require(source.use==Use::Indirect,"expected indirect draw source");
    const auto& limits=validator.limits;
    const auto& features=validator.features;
    const auto n=batch.maximum;
    require(n&&n<=limits.maxDrawIndirectCount,"invalid maximum draw count");
    require(n==1||features.multiDrawIndirect,"multiple draw commands require multiDrawIndirect");
    require(bool(batch.count)==bool(batch.checkedCount),"both draw count and checked count are required");
    require(!batch.count||features.drawIndirectCount,"GPU draw count requires drawIndirectCount");
    const U size=indices?20u:16u;
    if(!batch.stride&&n==1)batch.stride=size;
    require(batch.stride>=size&&batch.stride%4==0,"invalid draw command stride");
    const auto read=asRead(source);
    const auto raw=graph.resolve(read);
    require(raw.offset%4==0&&raw.bytes==commandSpan(n,batch.stride,bool(indices)),
            "expected aligned indirect draw commands with exact span");
    const auto dst=destination(graph,checked,VkDeviceSize(n)*pitch);
    require(raw.handle!=dst,"checked draw aliases command source");
    const auto prefix=raw.offset%limits.minStorageBufferOffsetAlignment;

    std::optional<Dispatch> checkCount,scan;
    VkBuffer countBuffer{};
    std::array<Binding,5> original{source,checked};
    std::array<Binding,3> fields{read,checked};
    if(batch.count){
        require(batch.count->use==Use::Indirect,"expected indirect draw count source");
        const auto countRead=asRead(*batch.count);
        const auto count=graph.resolve(countRead);
        require(count.offset%4==0&&count.bytes==4,"expected an aligned uint32 draw count");
        countBuffer=destination(graph,*batch.checkedCount,8);
        require(countBuffer!=dst&&countBuffer!=raw.handle&&countBuffer!=count.handle&&count.handle!=dst,
                "draw count validation buffers alias inputs or commands");
        const auto skip=count.offset%limits.minStorageBufferOffsetAlignment;
        const Settings words{U(skip/4),0,0,0,n};
        const std::array pair{countRead,*batch.checkedCount};
        checkCount=Dispatch(*validator.checkCount,graph,pair,words,{1,1,1},skip);
        fields[2]=asRead(*batch.checkedCount);
        fields[2].bytes=4;
        original[indices?3:2]=*batch.count;
        original[indices?4:3]=*batch.checkedCount;
    }
    U indexCount=0;
    if(indices){
        require(indices->use==Use::Index,"expected a uint32 index view");
        const auto view=graph.resolve(*indices);
        require((view.usage&VK_BUFFER_USAGE_INDEX_BUFFER_BIT)&&view.handle!=dst&&
                view.handle!=countBuffer&&view.offset%4==0&&view.bytes%4==0&&view.bytes<=limits.maxStorageBufferRange,
                "invalid uint32 index view");
        indexCount=U(view.bytes/4);
        // Bound dispatch size by the actual index allocation. Commands can
        // overlap or have uneven lengths, so both shader axes use a strided loop.
        const U x=std::min(ceilDiv(ceilDiv(indexCount,n),width),limits.maxComputeWorkGroupCount[0]);
        const U y=std::min(n,limits.maxComputeWorkGroupCount[1]);
        require(x&&y,"empty index view or invalid compute limits");
        const auto skip=view.offset%limits.minStorageBufferOffsetAlignment;
        const auto maximum=std::min(limits.maxDrawIndexedIndexValue,
                                    features.fullDrawIndexUint32?0xfffffffeu:0x00ffffffu);
        const Settings words{U(skip/4),bounds.vertexCapacity,maximum,x*width,n,y};
        const std::array pair{asRead(*indices),asUpdate(checked)};
        scan=Dispatch(validator.indices,graph,pair,words,{x,y,1},skip);
        original[2]=*indices;
    }
    const U groups=std::min(ceilDiv(n,width),limits.maxComputeWorkGroupCount[0]);
    require(groups,"invalid draw validation grid");
    const Settings words{U(prefix/4),bounds.vertexCapacity,bounds.maxInstances,indexCount,
                         n,batch.stride/4,U(features.drawIndirectFirstInstance),groups*width};
    const auto& pipeline=batch.count?*validator.counted:validator.commands;
    Dispatch command(pipeline,graph,std::span(fields).first(batch.count?3:2),words,{groups,1,1},prefix);
    state=std::make_shared<Data>(Data{std::move(command),std::move(scan),std::move(checkCount),original,n});
}

DrawCommand DrawGuard::add(Graph& graph,std::span<const Binding> fresh)const{
    require(bool(state),"missing indirect draw guard");
    const auto& data=*state;
    const bool indexed=data.indices.has_value();
    const size_t base=indexed?3:2;
    const size_t fieldCount=base+(data.checkCount?2:0);
    if(fresh.empty())fresh=std::span(data.fields).first(fieldCount);
    require(fresh.size()==fieldCount,"incomplete draw guard rebind");
    for(size_t i=0;i<fieldCount;++i)
        require(fresh[i].use==data.fields[i].use,"draw guard rebind changed access");

    DrawCommand draw;
    draw.generation=graph.generation();
    draw.maximum=data.maximum;
    draw.checked=destination(graph,fresh[1],VkDeviceSize(data.maximum)*pitch);
    draw.arguments={fresh[1].resource,Use::Indirect,0,commandSpan(data.maximum,pitch,indexed)};
    draw.status=draw.statusFor(0);
    if(indexed){
        const auto view=graph.resolve(fresh[2]);
        require((view.usage&VK_BUFFER_USAGE_INDEX_BUFFER_BIT)!=0,"missing index buffer usage");
        draw.indices=fresh[2];
        draw.indexBuffer=view.handle;
        draw.indexOffset=view.offset;draw.indexBytes=view.bytes;
    }
    std::array<Binding,3> fields{asRead(fresh[0]),fresh[1]};
    if(data.checkCount){
        const auto checked=fresh[base+1];
        draw.countBuffer=destination(graph,checked,8);
        draw.count=Binding{checked.resource,Use::Indirect,0,4};
        draw.countStatus=Binding{checked.resource,Use::StorageRead,4,4};
        const std::array pair{asRead(fresh[base]),checked};
        data.checkCount->add(graph,"Validate draw count",pair);
        fields[2]=asRead(checked);
        fields[2].bytes=4;
    }
    data.commands.add(graph,"Validate draw command",std::span(fields).first(data.checkCount?3:2));
    if(indexed){
        const std::array pair{asRead(fresh[2]),asUpdate(fresh[1])};
        data.indices->add(graph,"Validate draw indices",pair);
    }
    return draw;
}

Binding DrawCommand::statusFor(U command)const{
    require(command<capacity(),"draw status index out of bounds");
    return {arguments.resource,Use::StorageRead,VkDeviceSize(command)*pitch+20,4};
}

void DrawCopies::copy(Resources& pool,Binding source,Id target){
    require(source.use==Use::Vertex||source.use==Use::Index||source.use==Use::Indirect,
            "Expected a geometry input window");
    const auto input=graph.resolve(source);
    const auto output=graph.resolve({target,source.use});
    require(input.bytes==output.bytes&&input.handle!=output.handle&&!output.offset,
            "Expected a distinct geometry snapshot of matching size");
    for(const auto& entry:ranges)
        require(entry.to.index!=target.index,"Snapshot destination already used");
    source.bytes=input.bytes;
    pool.copy(source.resource,target,source.bytes,source.offset);
    ranges.push_back({source,target});
}
BufferView DrawCopies::resolve(Binding b)const{
    const auto input=graph.resolve(b);
    for(const auto& [from,to]:ranges){
        if(from.resource.index!=b.resource.index||from.resource.epoch!=b.resource.epoch||
           from.use!=b.use||from.offset>b.offset)continue;
        const auto offset=b.offset-from.offset;
        if(offset<from.bytes&&input.bytes<=from.bytes-offset)
            return graph.resolve({to,b.use,offset,input.bytes});
    }
    throw std::invalid_argument("Missing geometry snapshot range");
}
DrawPacket DrawCopies::retain(const DrawCommand& draw)const{
    require(bool(draw)&&draw.generation==graph.generation(),"Missing or stale retained draw command");
    require(draw.arguments.use==Use::Indirect&&bool(draw.indices)==bool(draw.indexBuffer)&&
            bool(draw.count)==bool(draw.countBuffer)&&(!draw.indices||draw.indices->use==Use::Index)&&
            (!draw.count||draw.count->use==Use::Indirect),"Changed checked draw inputs");
    DrawPacket result=draw;
    auto retained=[&](Binding binding,VkBuffer original,VkDeviceSize offset,VkDeviceSize size){
        const auto current=graph.resolve(binding);
        require(current.handle==original&&current.offset==offset&&current.bytes==size,
                "Checked draw binding changed before capture");
        return resolve(binding);
    };
    const auto commands=retained(draw.arguments,draw.checked,0,
                                  commandSpan(draw.maximum,pitch,bool(draw.indexBuffer)));
    require(!commands.offset,"Retained draw command must start at zero");
    result.checked=commands.handle;
    if(draw.indexBuffer){
        require(draw.indices.has_value(),"Missing checked indices");
        const auto indices=retained(*draw.indices,draw.indexBuffer,draw.indexOffset,draw.indexBytes);
        result.indexBuffer=indices.handle;result.indexOffset=indices.offset;
    }
    if(draw.countBuffer){
        require(draw.count.has_value(),"Missing checked draw count");
        const auto count=retained(*draw.count,draw.countBuffer,0,4);
        require(!count.offset,"Retained draw count must start at zero");
        result.countBuffer=count.handle;
    }
    return result;
}
void DrawPacket::record(VkCommandBuffer cmd)const{
    require(cmd&&checked,"empty indirect draw command");
    if(indexBuffer){
        vkCmdBindIndexBuffer(cmd,indexBuffer,indexOffset,VK_INDEX_TYPE_UINT32);
        if(countBuffer)vkCmdDrawIndexedIndirectCount(cmd,checked,0,countBuffer,0,maximum,pitch);
        else vkCmdDrawIndexedIndirect(cmd,checked,0,maximum,pitch);
    }else if(countBuffer)vkCmdDrawIndirectCount(cmd,checked,0,countBuffer,0,maximum,pitch);
    else vkCmdDrawIndirect(cmd,checked,0,maximum,pitch);
}
} // namespace studio::gpu::compute
