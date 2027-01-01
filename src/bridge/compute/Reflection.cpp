#include "Reflection.hpp"
#include "gpu/ShaderReflection.hpp"
#include "contracts/generated/SpirvImages.hpp"
#include <algorithm>
#include <stdexcept>

namespace studio::gpu::compute {
namespace {
using namespace wire;
void require(bool ok,const char* message){
    if(!ok)throw std::invalid_argument(message);
}
void field(const SpvReflectBlockVariable& v,BufferScalar scalar,uint32_t lanes,uint32_t offset,bool array=false){
    const auto* t=v.type_description;
    require(t&&v.offset==offset&&v.member_count==0,"Field offset or nesting mismatch");
    require(t->traits.array.dims_count==(array?1u:0u),"Unexpected array dimension");
    require(v.numeric.scalar.width==32&&!(t->type_flags&SPV_REFLECT_TYPE_FLAG_MATRIX)&&
            std::max(1u,v.numeric.vector.component_count)==lanes,"Field width or lane mismatch");
    const bool floating=scalar==BufferScalar::Float;
    require((t->type_flags&(floating?SPV_REFLECT_TYPE_FLAG_FLOAT:SPV_REFLECT_TYPE_FLAG_INT))&&
            (floating||v.numeric.scalar.signedness==uint32_t(scalar==BufferScalar::Int)),
            "Field scalar mismatch");
}
void texture(const SpvReflectDescriptorBinding& d,const StoragePort& port,const TextureSpec& layout){
    const bool sampled=port.access==BufferAccess::Read;
    require(d.set==0&&d.count==1&&!d.array.dims_count&&d.name&&d.name==port.name,
            "Image name or binding mismatch");
    require(d.descriptor_type==(sampled?SPV_REFLECT_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
                                        SPV_REFLECT_DESCRIPTOR_TYPE_STORAGE_IMAGE),
            "Image descriptor access mismatch");
    const auto& image=d.image;
    require(port.image&&image.dim==SpvDim2D&&image.ms==0&&image.depth!=1&&
            image.arrayed==uint32_t(port.image->layers>1)&&image.sampled==(sampled?1u:2u),
            "Image dimension or array mismatch");
    require(image.image_format==contract::imageFormat(layout.format),
            "Image format mismatch");
    const auto* t=d.type_description;
    const auto scalar=contract::texel(layout.format).scalar;
    const bool floating=scalar==BufferScalar::Float;
    require(t&&t->traits.numeric.scalar.width==32&&
            (t->type_flags&(floating?SPV_REFLECT_TYPE_FLAG_FLOAT:SPV_REFLECT_TYPE_FLAG_INT))&&
            (floating||t->traits.numeric.scalar.signedness==uint32_t(scalar==BufferScalar::Int)),
            "Image scalar mismatch");
    const auto flags=d.decoration_flags;
    require((sampled||!(flags&SPV_REFLECT_DECORATION_NON_WRITABLE))&&
            (port.access==BufferAccess::Write||!(flags&SPV_REFLECT_DECORATION_NON_READABLE)),
            "Image access decoration mismatch");
}
const SpvReflectBlockVariable& storageArray(const SpvReflectDescriptorBinding& d,std::string_view name,
                                             BufferAccess access,uint32_t stride){
    require(d.set==0&&d.count==1&&!d.array.dims_count&&
            d.descriptor_type==SPV_REFLECT_DESCRIPTOR_TYPE_STORAGE_BUFFER,"Expected one SSBO in set zero");
    require(d.name&&name==d.name,"Shader binding name mismatch");
    require(d.block.member_count==1,"Expected single runtime SSBO array");
    const auto& item=d.block.members[0];
    const auto flags=d.decoration_flags|d.block.decoration_flags|item.decoration_flags;
    require(bool(flags&SPV_REFLECT_DECORATION_NON_WRITABLE)==(access==BufferAccess::Read)&&
            (!(flags&SPV_REFLECT_DECORATION_NON_READABLE)||access==BufferAccess::Write),
            "Storage access mismatch");
    const auto* type=item.type_description;
    require(item.offset==0&&type&&type->op==SpvOpTypeRuntimeArray&&type->traits.array.dims_count==1&&
            type->traits.array.dims[0]==SPV_REFLECT_ARRAY_DIM_RUNTIME&&
            type->traits.array.stride==stride,"Storage array or stride mismatch");
    return item;
}
void storage(const SpvReflectDescriptorBinding& d,const StoragePort& port,const BufferSpec* layout){
    const auto& item=storageArray(d,port.name,port.access,layout?layout->stride:port.view?16u:4u);
    if(!layout&&port.view){
        require(!port.publication&&port.access==BufferAccess::Read,"Expected read-only projection input");
        field(item,BufferScalar::Float,4,0,true);
        return;
    }
    if(!layout){
        require(port.publication&&port.access==BufferAccess::Read,"Expected read-only published input");
        field(item,BufferScalar::UInt,1,0,true);
        return;
    }
    const auto& buffer=*layout;
    if(buffer.fields.size()==1){
        const auto& f=buffer.fields.front();
        field(item,f.scalar,f.lanes,f.offset,true);
    }else{
        require(item.member_count==buffer.fields.size(),"Storage field count mismatch");
        for(uint32_t i=0;i<item.member_count;++i){
            const auto& v=item.members[i];
            const auto& f=buffer.fields[i];
            require(v.name&&f.name==v.name,"Storage field name mismatch");
            field(v,f.scalar,f.lanes,f.offset);
        }
    }
}
void checkEntry(const ShaderReflection& reflection,std::string_view entry,uint32_t x,uint32_t y,uint32_t z){
    require(reflection.matches(entry,VK_SHADER_STAGE_COMPUTE_BIT),"Compute entry mismatch");
    const auto& m=reflection.module;
    require(!m.spec_constant_count,"Compute specializations must be baked");
    const auto& group=m.entry_points[0].local_size;
    require(x==group.x&&y==group.y&&z==group.z,"Workgroup size mismatch");
}
void checkPush(const SpvReflectShaderModule& m,size_t params){
    require(m.push_constant_block_count==uint32_t(params>0),"Push constant block mismatch");
    if(!params)return;
    const auto& block=m.push_constant_blocks[0];
    // block.size may include tail padding. The shader ABI is the exact
    // sequence of statically declared 32-bit fields, with no holes.
    require(!block.offset&&block.member_count==params,"Push constant word count mismatch");
    for(uint32_t i=0;i<params;++i)field(block.members[i],BufferScalar::UInt,1,i*4);
}
}
void reflect(std::span<const uint32_t> words,const wire::TemporalKernel& kernel){
    const ShaderReflection reflection(words);
    const auto& m=reflection.module;
    checkEntry(reflection,kernel.entry,kernel.threads,1,1);
    const auto count=kernel.streams.size();
    const auto params=1+count+(kernel.params?kernel.params->size():0);
    require(count>0&&params<=32,"Invalid temporal push constant extent");
    // Slang lowers a single ByteAddressBuffer to one or more SSBO
    // variables when aligned vector and scalar stores use the same binding.
    // Check each variable against that binding and require exact coverage.
    std::vector<uint8_t> used(3*count);
    for(uint32_t i=0;i<m.descriptor_binding_count;++i){
        const auto& d=m.descriptor_bindings[i];
        require(d.binding<used.size(),"Temporal binding count mismatch");
        const auto& stream=kernel.streams[d.binding/3];
        constexpr const char* suffix[]{"Previous","Current","Output"};
        const auto access=d.binding%3==2?BufferAccess::Write:BufferAccess::Read;
        require(d.block.member_count==1,"Expected a raw temporal buffer");
        const auto lanes=std::max(1u,d.block.members[0].numeric.vector.component_count);
        require(lanes==1||lanes==2||lanes==4,"Unexpected raw vector width");
        const auto& item=storageArray(d,stream.name+suffix[d.binding%3],access,lanes*sizeof(uint32_t));
        field(item,BufferScalar::UInt,lanes,0,true);
        require(!(used[d.binding]&lanes),"Duplicate temporal storage type");
        used[d.binding]|=uint8_t(lanes);
    }
    require(std::ranges::find(used,0)==used.end(),"Temporal binding count mismatch");
    checkPush(m,params);
    const auto* members=m.push_constant_blocks[0].members;
    require(members[0].name&&std::string_view(members[0].name)=="phaseBits","Missing temporal phase");
    for(size_t i=0;i<count;++i){
        const auto* name=members[1+i].name;
        require(name&&kernel.streams[i].name+"Count"==name,"Temporal count parameter mismatch");
    }
}
void reflect(std::span<const uint32_t> words,const wire::ComputeKernel& kernel,
             std::span<const PortLayout> layouts){
    using namespace wire;
    const ShaderReflection reflection(words);
    const auto& m=reflection.module;
    const auto& t=kernel.threads;
    checkEntry(reflection,kernel.entry,t.x,t.y,t.z);
    require(layouts.size()==kernel.ports.size()&&m.descriptor_binding_count==kernel.ports.size(),
            "Storage binding count mismatch");
    std::vector<bool> used(layouts.size());
    for(uint32_t i=0;i<m.descriptor_binding_count;++i){
        const auto& d=m.descriptor_bindings[i];
        require(d.binding<layouts.size()&&!used[d.binding],"Noncontiguous or duplicate storage binding");
        used[d.binding]=true;
        const auto& layout=layouts[d.binding];
        const auto& port=kernel.ports[d.binding];
        if(layout.image)texture(d,port,*layout.image);
        else storage(d,port,layout.buffer);
    }
    const bool count=std::holds_alternative<ElementGrid>(kernel.grid.value);
    const size_t authorWords=(kernel.params?kernel.params->size():0u)+size_t(count);
    const size_t params=authorWords+4*std::ranges::count_if(kernel.ports,[](const auto& p){return p.publication.has_value();});
    checkPush(m,params);
    if(!params)return;
    const auto& block=m.push_constant_blocks[0];
    if(count)require(block.members[0].name&&std::string_view(block.members[0].name)=="count",
                     "Missing element count");
    size_t word=authorWords;
    for(size_t i=0;i<kernel.ports.size();++i)if(kernel.ports[i].publication){
        const auto prefix="studioInput"+std::to_string(i);
        for(const auto* fieldName:{"Offset","Stride","Count","Status"}){
            auto* name=block.members[word++].name;
            require(name&&name==prefix+fieldName,"Published parameter contract mismatch");
        }
    }
}
}
