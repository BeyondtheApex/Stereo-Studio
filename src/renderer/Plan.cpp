#include "Compiled.hpp"
#include "modules/PassSet.hpp"
#include "TraceInterface.hpp"
#include "MeshInterface.hpp"
#include "core/Document.hpp"
#include "contracts/generated/RendererIRJson.hpp"
#include "core/Words.hpp"
#include <algorithm>
#include <bit>
#include <cstring>
#include <cmath>
#include <fstream>
#include <set>
#include <tuple>
#include <nlohmann/json.hpp>
#include "SamplePairs.hpp"
#include "gpu/ImageFormats.hpp"

namespace studio::render {
using namespace wire;
using gpu::Use;
VkFormat formatOf(RenderFormat f){
    switch(f){
    case RenderFormat::Buffer:return VK_FORMAT_UNDEFINED;
    case RenderFormat::R8G8B8A8:return VK_FORMAT_R8G8B8A8_UNORM;
    case RenderFormat::SRGB8:return VK_FORMAT_R8G8B8A8_SRGB;
    case RenderFormat::RGBA16F:return VK_FORMAT_R16G16B16A16_SFLOAT;
    case RenderFormat::RGBA32F:return VK_FORMAT_R32G32B32A32_SFLOAT;
    case RenderFormat::R32U:return VK_FORMAT_R32_UINT;
    case RenderFormat::R8:return VK_FORMAT_R8_UNORM;
    case RenderFormat::RG8:return VK_FORMAT_R8G8_UNORM;
    case RenderFormat::R16F:return VK_FORMAT_R16_SFLOAT;
    case RenderFormat::RG16F:return VK_FORMAT_R16G16_SFLOAT;
    case RenderFormat::R32F:return VK_FORMAT_R32_SFLOAT;
    case RenderFormat::R11G11B10F:return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case RenderFormat::BC5:return VK_FORMAT_BC5_UNORM_BLOCK;
    case RenderFormat::BC5S:return VK_FORMAT_BC5_SNORM_BLOCK;
    case RenderFormat::BC6H:return VK_FORMAT_BC6H_UFLOAT_BLOCK;
    case RenderFormat::BC6HS:return VK_FORMAT_BC6H_SFLOAT_BLOCK;
    case RenderFormat::BC7:return VK_FORMAT_BC7_UNORM_BLOCK;
    case RenderFormat::BC7SRGB:return VK_FORMAT_BC7_SRGB_BLOCK;
    case RenderFormat::Depth32:return VK_FORMAT_D32_SFLOAT;
    }
    throw std::invalid_argument("Unsupported format");
}
VkShaderStageFlagBits stageOf(RenderStage s){
    switch(s){
    case RenderStage::Mesh:return VK_SHADER_STAGE_MESH_BIT_EXT;
    case RenderStage::Task:return VK_SHADER_STAGE_TASK_BIT_EXT;
    case RenderStage::Vertex:return VK_SHADER_STAGE_VERTEX_BIT;
    case RenderStage::Fragment:return VK_SHADER_STAGE_FRAGMENT_BIT;
    case RenderStage::Compute:return VK_SHADER_STAGE_COMPUTE_BIT;
    case RenderStage::Generation:return VK_SHADER_STAGE_RAYGEN_BIT_KHR;
    case RenderStage::Miss:return VK_SHADER_STAGE_MISS_BIT_KHR;
    case RenderStage::ClosestHit:return VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
    case RenderStage::AnyHit:return VK_SHADER_STAGE_ANY_HIT_BIT_KHR;
    case RenderStage::Intersection:return VK_SHADER_STAGE_INTERSECTION_BIT_KHR;
    case RenderStage::Callable:return VK_SHADER_STAGE_CALLABLE_BIT_KHR;
    }
    throw std::invalid_argument("Unsupported stage");
}
Use accessOf(RenderAccess a){
    switch(a){
    case RenderAccess::Read:return Use::StorageRead;
    case RenderAccess::Write:return Use::StorageWrite;
    case RenderAccess::Update:return Use::StorageUpdate;
    case RenderAccess::Sample:return Use::Sample;
    case RenderAccess::Uniform:return Use::Uniform;
    default:throw std::invalid_argument("Expected a resource argument");
    }
}
namespace {
using namespace std::string_view_literals;
void require(bool ok,std::string_view message){
    if(!ok)throw std::invalid_argument(std::string(message));
}
VkFormat vertexFormat(const RenderAttribute& a){
    static constexpr VkFormat formats[][4]={
        {VK_FORMAT_R32_SFLOAT,VK_FORMAT_R32G32_SFLOAT,VK_FORMAT_R32G32B32_SFLOAT,VK_FORMAT_R32G32B32A32_SFLOAT},
        {VK_FORMAT_R32_SINT,VK_FORMAT_R32G32_SINT,VK_FORMAT_R32G32B32_SINT,VK_FORMAT_R32G32B32A32_SINT},
        {VK_FORMAT_R32_UINT,VK_FORMAT_R32G32_UINT,VK_FORMAT_R32G32B32_UINT,VK_FORMAT_R32G32B32A32_UINT}
    };
    require(a.lanes>=1&&a.lanes<=4&&size_t(a.scalar)<std::size(formats),"Invalid vertex component");
    return formats[size_t(a.scalar)][a.lanes-1];
}
template<class T> uint32_t resolve(const T& rows,std::string_view name){
    for(uint32_t i=0;i<rows.size();++i)if(rows[i].name==name)return i;
    throw std::invalid_argument("Unknown port "+std::string(name));
}
void unique(std::set<std::string>& keys,const std::string& key){
    require(!key.empty()&&key.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-")==key.npos&&
            keys.insert(key).second,"Invalid or duplicate name "+key);
}
bool isBuffer(const RenderResource& r){return r.format==RenderFormat::Buffer;}
VkExtent2D extent(const RenderResource& r,uint32_t mip){
    return {std::max(1u,r.width>>mip),std::max(1u,r.height>>mip)};
}
struct Access { RenderSlice slice;Use use;bool reads; };
bool writes(Use u){
    return u==Use::StorageWrite||u==Use::StorageUpdate||u==Use::Color||u==Use::Depth||u==Use::CopyDst;
}
bool overlap(const RenderSlice& a,const RenderSlice& b){
    return a.index==b.index&&a.mip==b.mip&&a.first<b.first+b.count&&b.first<a.first+a.count;
}
// Within a mip the initialized intervals stay disjoint and coalesced. This
// also lets two adjacent copy operations define one contiguous output.
void cover(std::vector<RenderSlice>& ranges,RenderSlice s){
    for(auto& v:ranges)if(v.mip==s.mip&&s.first<=v.first+v.count&&v.first<=s.first+s.count){
        auto end=std::max(v.first+v.count,s.first+s.count);
        s.first=std::min(s.first,v.first);s.count=end-s.first;
        v.count=0;
    }
    std::erase_if(ranges,[](const auto& v){return !v.count;});
    ranges.push_back(s);
}
bool removeRange(std::vector<RenderSlice>& ranges,const RenderSlice& s){
    const auto end=s.first+s.count;
    bool changed=false;
    for(size_t i=ranges.size();i-->0;){
        auto& v=ranges[i];
        if(!overlap(v,s))continue;
        changed=true;
        auto tail=v.first+v.count;
        if(v.first<s.first){
            v.count=s.first-v.first;
            if(tail>end)ranges.push_back({s.index,s.mip,end,tail-end});
        }else if(tail>end){v.first=end;v.count=tail-end;}
        else ranges.erase(ranges.begin()+i);
    }
    return changed;
}
struct Compiler {
    Plan::Data& data;
    const std::filesystem::path dir;
    std::vector<std::vector<Access>> steps;
    std::vector<std::vector<RenderSlice>> defined;
    std::vector<Access>* current{};
    std::set<uint32_t> mutated,fixed;
    std::set<std::string> instances;
    modules::Manifests manifests;
    bool host{};
    const RenderResource& resource(const RenderSlice& s,bool sample=false)const{
        require(s.index<data.ir.resources.size(),"Resource index out of range");
        auto& r=data.ir.resources[s.index];
        uint32_t limit=isBuffer(r)?r.width:r.layers;
        require(s.count&&s.first<limit&&s.count<=limit-s.first&&s.mip<r.mips&&
            (!s.levels||(sample&&!isBuffer(r)&&*s.levels&&*s.levels<=r.mips-s.mip))&&
            (!isBuffer(r)||!(s.first%4||s.count%4)),r.name+" invalid slice");
        return r;
    }
    void touch(const RenderSlice& s,Use u,bool load=false,bool store=true){
        auto& r=resource(s,u==Use::Sample);
        require(!r.external||!writes(u),r.name+" cannot overwrite a borrowed resource");
        require(!r.streamMips.value_or(false)||(u==Use::Sample&&!s.mip&&!s.levels),
            r.name+" streaming requires the resident chain");
        require(!r.external||isBuffer(r)||u==Use::Sample,r.name+" read the published sample view");
        // Liveness and initialization cover every selected level independently.
        uint32_t levels=u==Use::Sample?imageLevels(r,s):1;
        for(uint32_t mip=s.mip;mip<s.mip+levels;++mip)touchLevel({s.index,mip,s.first,s.count},r,u,load,store);
    }
    void touchLevel(const RenderSlice& s,const RenderResource& r,Use u,bool load,bool store){
        bool reads=load||!writes(u)||u==Use::StorageUpdate;
        if(reads){
            require(std::ranges::any_of(defined[s.index],[&](const auto& v){
                return v.mip==s.mip&&s.first>=v.first&&s.first+s.count<=v.first+v.count;
            }),r.name+" uninitialized read");
        }
        for(auto& a:*current)if(overlap(a.slice,s)){
            require(!writes(a.use)&&!writes(u)&&a.use==u,r.name+" overlapping writes or mixed use");
            if(a.slice==s)return;
        }
        current->push_back({s,u,reads});
        if(writes(u)){
            require(!fixed.contains(s.index),r.name+" cannot overwrite fixed geometry");
            mutated.insert(s.index);
            if(store)cover(defined[s.index],s);
            else removeRange(defined[s.index],s);
        }
    }
    void declare(){
        std::set<std::string> names;
        defined.resize(data.ir.resources.size());
        for(auto& r:data.ir.resources){
            unique(names,r.name);
            const bool buffer=isBuffer(r);
            const auto format=formatOf(r.format);
            require(!gpu::blockTexture(format)||r.samples==1,r.name+" compressed images cannot be multisampled");
            require((r.format==RenderFormat::Depth32)==(r.semantic==RenderSemantic::Depth)&&
                (r.format!=RenderFormat::R32U||r.semantic==RenderSemantic::Data)&&
                ((r.format!=RenderFormat::SRGB8&&r.format!=RenderFormat::BC7SRGB)||r.semantic==RenderSemantic::Linear),r.name+" incompatible data semantics");
            if(buffer)require(!r.depth&&!r.cube&&!(r.width%4)&&r.height==1&&r.mips==1&&r.layers==1&&r.samples==1&&
                r.semantic==RenderSemantic::Data,r.name+" invalid buffer dimensions");
            else require(r.width<=65536&&r.height<=65536&&r.layers<=65536&&
                (!r.depth||(*r.depth&&*r.depth<=65536))&&imageShape(r).valid({r.width,r.height},r.layers,r.mips,r.samples),
                r.name+" invalid image dimensions");
            require(!r.external||!r.initial,r.name+" invalid external input");
            require(!r.streamMips||(!buffer&&r.external&&r.samples==1&&r.mips>1),
                r.name+" mip streaming needs a single-sampled external mip chain");
            Storage storage{format};
            if(r.initial){
                const auto bytes=buffer?r.width:gpu::imageBytes(format,{r.width,r.height,imageShape(r).slices(0)},r.layers);
                require(bytes/4+bool(bytes%4)==r.initial->size()&&r.samples==1,r.name+" initial data extent");
                require(!(bytes%4)||!(r.initial->back()>>(8*(bytes%4))),r.name+" nonzero image padding");
                storage.initialBytes=size_t(bytes);
            }
            if(r.initial||r.external)for(uint32_t i=0;i<(r.external?r.mips:1);++i)
                defined[data.storage.size()].push_back({uint32_t(data.storage.size()),i,0,buffer?r.width:r.layers});
            data.storage.push_back(storage);
        }
    }
    const Shader* shader(Pass& pass,const RenderShader& s,RenderStage stage,const RenderDraw* draw=nullptr,bool optional=false){
        require(stage==s.stage,s.entry+" stage mismatch");
        auto [it,added]=data.programs.try_emplace(s.module);
        auto& program=it->second;
        if(added)program.words=readShader(dir/(s.module+".spv"),s.module,s.entry);
        gpu::ShaderReflection reflection(program.words);
        const auto& m=reflection.module;
        if(added)program.pairs=samplePairs(program.words,m);
        for(uint32_t i=0;i<m.capability_count;++i){
            program.drawParameters|=m.capabilities[i].value==SpvCapabilityDrawParameters;
            program.rayQuery|=m.capabilities[i].value==SpvCapabilityRayQueryKHR;
            pass.images.extendedStorage|=m.capabilities[i].value==SpvCapabilityStorageImageExtendedFormats;
            pass.arithmetic.float16|=m.capabilities[i].value==SpvCapabilityFloat16;
            pass.arithmetic.int16|=m.capabilities[i].value==SpvCapabilityInt16;
        }
        pass.rayQuery|=program.rayQuery;
        require(reflection.matches(s.entry,stageOf(stage)),s.entry+" SPIR-V entry mismatch");
        require(!m.spec_constant_count,s.entry+" shader specializations must be baked");
        require(m.descriptor_binding_count==s.args.size(),s.entry+" descriptor count");
        require(m.push_constant_block_count==(s.constants.empty()?0u:1u)&&
            (s.constants.empty()||(m.push_constant_blocks[0].offset==0&&
            m.push_constant_blocks[0].size==s.constants.size()*4)),s.entry+" push constant range");
        if(!s.constants.empty()){
            require(!pass.constants||*pass.constants==s.constants,s.entry+" incompatible stage constants");
            pass.constants=&s.constants;
            pass.constantStages|=stageOf(stage);
        }
        if(stage==RenderStage::Compute){
            const auto& size=m.entry_points[0].local_size;
            program.local={size.x,size.y,size.z};
        }
        if(stage==RenderStage::Vertex){
            const auto& stream=draw->stream;
            uint32_t inputs=0;
            for(uint32_t i=0;i<m.input_variable_count;++i){
                auto& v=*m.input_variables[i];
                if(v.built_in>=0)continue;
                require(stream.has_value(),s.entry+" needs a vertex stream");
                auto it=std::ranges::find(stream->attributes,v.location,&RenderAttribute::location);
                require(it!=stream->attributes.end()&&v.format==SpvReflectFormat(vertexFormat(*it))&&
                    !v.array.dims_count&&!v.numeric.matrix.column_count,s.entry+" vertex input type or location");
                pass.attributes.push_back({it->location,0,vertexFormat(*it),it->offset});
                ++inputs;
            }
            require(stream?inputs&&inputs==stream->attributes.size():inputs==0,s.entry+" vertex input count");
            std::ranges::sort(pass.attributes,{},&VkVertexInputAttributeDescription::location);
        }
        // An uninstantiated template has no attachment formats yet.
        // Concrete commands always validate the full fragment interface.
        if(stage==RenderStage::Fragment&&draw){
            std::set<uint32_t> locations;
            for(uint32_t i=0;i<m.output_variable_count;++i){
                const auto& v=*m.output_variables[i];
                if(v.built_in>=0)continue;
                require(v.location<draw->colors.size()&&locations.insert(v.location).second,s.entry+" color output location");
                auto f=host?pass.colorFormats[v.location]:formatOf(resource(draw->colors[v.location].view).format);
                const bool uintType=v.format==SPV_REFLECT_FORMAT_R32_UINT;
                const bool scalar=f==VK_FORMAT_R8_UNORM||f==VK_FORMAT_R16_SFLOAT||f==VK_FORMAT_R32_SFLOAT;
                const bool pair=f==VK_FORMAT_R8G8_UNORM||f==VK_FORMAT_R16G16_SFLOAT;
                const bool rgb=f==VK_FORMAT_B10G11R11_UFLOAT_PACK32;
                const bool match=v.format==SPV_REFLECT_FORMAT_R32G32B32A32_SFLOAT||
                    (scalar&&v.format==SPV_REFLECT_FORMAT_R32_SFLOAT)||
                    (pair&&v.format==SPV_REFLECT_FORMAT_R32G32_SFLOAT)||
                    (rgb&&v.format==SPV_REFLECT_FORMAT_R32G32B32_SFLOAT);
                require(f==VK_FORMAT_R32_UINT?uintType:match,s.entry+" attachment type mismatch");
            }
            require(locations.size()==draw->colors.size(),s.entry+" missing color output");
        }
        std::set<std::string> names;
        std::set<uint32_t> slots;
        for(const auto& arg:s.args){
            unique(names,arg.name);
            auto label=s.entry+"."+arg.name;
            if(draw&&draw->mesh)require(arg.access!=RenderAccess::Write&&arg.access!=RenderAccess::Update,
                                       label+" mesh resources are read-only");
            if(host)require(!arg.view&&!arg.views&&!arg.table&&!arg.acceleration&&arg.access!=RenderAccess::Query,
                            label+" expected a scalar unbound argument");
            require(!arg.sampling||(!arg.sampler&&arg.access==RenderAccess::Sampler),label+" invalid sampler descriptor");
            require(!arg.sampler||arg.access==RenderAccess::Sampler&&
                size_t(*arg.sampler)<std::size(RenderSamplerNames),label+" invalid sampler");
            require(slots.insert(arg.binding).second,label+" duplicate binding");
            const auto* d=spvReflectGetDescriptorBinding(&m,arg.binding,0,nullptr);
            require(d&&d->name&&d->name==arg.name,label+" descriptor mismatch");
            const auto count=arg.views?uint32_t(arg.views->size()):1u;
            uint32_t capacity=count,allocated=count;
            VkDescriptorBindingFlags flags{};
            if(arg.views){
                const uint32_t reflected=arg.table?0:count;
                require(!arg.view&&!arg.acceleration&&arg.access==RenderAccess::Sample&&count&&
                    d->descriptor_type==SPV_REFLECT_DESCRIPTOR_TYPE_SAMPLED_IMAGE&&d->count==reflected&&
                    d->array.dims_count==1&&d->array.dims[0]==reflected,label+" invalid sampled image table");
                pass.sampledImageIndexing=true;
                if(const auto& t=arg.table){
                    pass.images.runtimeArrays=true;
                    capacity=t->capacity;
                    allocated=t->variable.value_or(capacity);
                    require(count<=allocated&&allocated<=capacity&&(count==allocated||t->partial.value_or(false)),
                        label+" invalid runtime table");
                    if(t->variable){
                        flags|=VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT;
                        pass.variableCount=allocated;
                        pass.images.variableDescriptors=true;
                    }
                    if(t->partial.value_or(false)){
                        flags|=VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
                        pass.images.partiallyBound=true;
                    }
                    if(t->updateAfterBind.value_or(false)){
                        flags|=VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
                        pass.images.updateAfterBind=true;
                    }
                }
            }else require(!arg.table&&d->count==1&&!d->array.dims_count,label+" expected scalar descriptor");
            const auto prior=std::ranges::find(pass.arguments,arg.binding,&Argument::binding);
            const bool shared=prior!=pass.arguments.end();
            // A fixed array and an unsized array can have identical allocation counts and flags.
            if(shared)require(prior->descriptorCount==capacity&&prior->table==bool(arg.views)&&
                              prior->runtimeTable==bool(arg.table)&&
                              prior->activeCount==count&&prior->allocationCount==allocated&&prior->flags==flags,
                              label+" incompatible table layout");
            else require(pass.bindingCount++<128,label+" too many descriptor bindings");
            for(uint32_t index=0;index<count;++index){
                const auto* view=arg.views?&(*arg.views)[index]:arg.view?&*arg.view:nullptr;
                Argument a{};
                a.stages=stageOf(stage);
                a.binding=arg.binding;
                a.element=index;
                a.descriptorCount=capacity;
                a.allocationCount=allocated;
                a.activeCount=count;
                a.flags=flags;
                a.table=bool(arg.views);
                a.runtimeTable=bool(arg.table);
                a.type=VkDescriptorType(d->descriptor_type);
                if(arg.access!=RenderAccess::Query)require(!arg.acceleration,label+" unexpected acceleration reference");
                if(arg.access==RenderAccess::Query){
                    require(!view&&arg.acceleration&&*arg.acceleration<pass.index&&
                        a.type==VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,label+" invalid acceleration reference");
                    a.acceleration=*arg.acceleration;
                    auto& source=data.ir.steps[a.acceleration].value;
                    require(std::holds_alternative<RenderBuild>(source)||std::holds_alternative<RenderAcquire>(source),
                            label+" expected a build or a published acceleration structure");
                    const bool trace=std::holds_alternative<RenderTrace>(data.ir.steps[pass.index].value);
                    a.use=trace?Use::TraceAS:Use::QueryAS;
                    pass.rayQuery|=!trace;
                }else if(arg.access==RenderAccess::Sampler){
                    require(!view&&a.type==VK_DESCRIPTOR_TYPE_SAMPLER,label+" sampler mismatch");
                    const auto spec=Sampling::of(arg);
                    auto i=std::ranges::find(data.samplers,spec);
                    a.sampler=uint32_t(i-data.samplers.begin());
                    if(i==data.samplers.end())data.samplers.push_back(spec);
                }else{
                    require(host||view,label+" missing view");
                    if(view)a.slice=*view;
                    a.use=accessOf(arg.access);
                    const auto* r=view?&resource(*view,a.use==Use::Sample):nullptr;
                    const bool buffer=r?isBuffer(*r):
                        a.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER||a.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                    if(buffer){
                        if(a.use==Use::Uniform){
                            a.minimum=d->block.size;
                            require(a.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER&&(host||a.slice.count>=a.minimum),
                                    label+" invalid uniform range");
                        }else{
                            require(a.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER&&a.use!=Use::Sample&&
                                d->block.member_count==1,label+" expected a single storage array");
                            const auto& item=d->block.members[0];
                            const auto* t=item.type_description;
                            require(t&&t->op==SpvOpTypeRuntimeArray&&t->traits.array.stride&&
                                (host||!(a.slice.count%t->traits.array.stride)),label+" storage stride");
                            a.stride=t->traits.array.stride;
                            const auto flags=d->decoration_flags|d->block.decoration_flags|item.decoration_flags;
                            require(bool(flags&SPV_REFLECT_DECORATION_NON_WRITABLE)==(a.use==Use::StorageRead)&&
                                (!(flags&SPV_REFLECT_DECORATION_NON_READABLE)||a.use==Use::StorageWrite),label+" storage access");
                        }
                    }else{
                        const bool sampled=a.use==Use::Sample;
                        require((sampled||a.use==Use::StorageWrite||a.use==Use::StorageUpdate)&&
                            a.type==(sampled?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_IMAGE),
                            label+" image view mismatch");
                        if(d->image.dim==SpvDim2D)a.imageType=d->image.arrayed?VK_IMAGE_VIEW_TYPE_2D_ARRAY:VK_IMAGE_VIEW_TYPE_2D;
                        else if(d->image.dim==SpvDim3D&&!d->image.arrayed&&!d->image.ms)a.imageType=VK_IMAGE_VIEW_TYPE_3D;
                        else if(d->image.dim==SpvDimCube&&sampled&&!d->image.ms){
                            a.imageType=d->image.arrayed?VK_IMAGE_VIEW_TYPE_CUBE_ARRAY:VK_IMAGE_VIEW_TYPE_CUBE;
                            pass.images.cubeArray|=bool(d->image.arrayed);
                        }else require(false,label+" unsupported image dimension");
                        require(!r||(bool(d->image.ms)==(r->samples>1)&&imageShape(*r).accepts(a.imageType,a.slice.first,a.slice.count)),
                            label+" image view mismatch");
                        a.multisampled=d->image.ms!=0;
                        auto* t=d->type_description;
                        const bool integer=r?r->format==RenderFormat::R32U:t&&(t->type_flags&SPV_REFLECT_TYPE_FLAG_INT);
                        a.unsignedTexels=integer;
                        require(t&&t->traits.numeric.scalar.width==32&&
                            (t->type_flags&(integer?SPV_REFLECT_TYPE_FLAG_INT:SPV_REFLECT_TYPE_FLAG_FLOAT))&&
                            (!integer||!t->traits.numeric.scalar.signedness),label+" texel type");
                        if(!sampled){
                            const auto f=d->image.image_format;
                            a.storageFormat=f==SpvImageFormatR32ui?VK_FORMAT_R32_UINT:
                                f==SpvImageFormatR8?VK_FORMAT_R8_UNORM:
                                f==SpvImageFormatRg8?VK_FORMAT_R8G8_UNORM:
                                f==SpvImageFormatR16f?VK_FORMAT_R16_SFLOAT:
                                f==SpvImageFormatRg16f?VK_FORMAT_R16G16_SFLOAT:
                                f==SpvImageFormatR32f?VK_FORMAT_R32_SFLOAT:
                                f==SpvImageFormatR11fG11fB10f?VK_FORMAT_B10G11R11_UFLOAT_PACK32:
                                f==SpvImageFormatRgba8?VK_FORMAT_R8G8B8A8_UNORM:
                                f==SpvImageFormatRgba16f?VK_FORMAT_R16G16B16A16_SFLOAT:
                                f==SpvImageFormatRgba32f?VK_FORMAT_R32G32B32A32_SFLOAT:VK_FORMAT_UNDEFINED;
                            require(a.storageFormat&&(!r||formatOf(r->format)==a.storageFormat),label+" storage image format");
                        }
                    }
                }
                if(optional&&a.use==Use::StorageWrite)a.use=Use::StorageUpdate;
                if(shared){
                    auto& old=prior[index];
                    require(old.slice==a.slice&&old.type==a.type&&old.imageType==a.imageType&&old.sampler==a.sampler&&
                        old.acceleration==a.acceleration&&old.use==a.use&&old.stride==a.stride&&
                        old.unsignedTexels==a.unsignedTexels&&old.multisampled==a.multisampled&&old.storageFormat==a.storageFormat,
                        label+" incompatible shared binding");
                    old.minimum=std::max(old.minimum,a.minimum);
                    old.stages|=a.stages;
                }else{
                    if(view)touch(a.slice,a.use);
                    pass.arguments.push_back(a);
                }
            }
        }
        if(pass.variableCount){
            const auto highest=std::ranges::max_element(pass.arguments,{},&Argument::binding)->binding;
            for(auto& a:pass.arguments)if(a.flags&VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT)
                require(a.binding==highest,s.entry+" variable table must have the highest binding");
        }
        for(const auto& pair:program.pairs){
            auto it=std::ranges::find(pass.arguments,pair.sampler,&Argument::binding);
            require(it!=pass.arguments.end()&&it->type==VK_DESCRIPTOR_TYPE_SAMPLER,s.entry+" missing sampler");
            const auto& sampler=data.samplers[it->sampler];
            require(bool(sampler.compare)==pair.comparison,s.entry+" sampler comparison mismatch");
            const bool linear=!pair.comparison&&(sampler.min==VK_FILTER_LINEAR||sampler.mag==VK_FILTER_LINEAR||
                sampler.mip==VK_SAMPLER_MIPMAP_MODE_LINEAR||sampler.anisotropy>1);
            for(auto& image:pass.arguments)if(image.binding==pair.image){
                require(image.type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE&&(!pair.comparison||host||
                    data.storage[image.slice.index].format==VK_FORMAT_D32_SFLOAT),s.entry+" comparison requires depth");
                require(!linear||!image.unsignedTexels,s.entry+" filtering integer image");
                image.comparison|=pair.comparison;
                image.linear|=linear;
            }
        }
        return &program;
    }
    void commands(const std::optional<RenderSlice>& args,uint64_t size){
        if(!args)return;
        require(isBuffer(resource(*args))&&args->count==size,"Invalid indirect range");
        // Untrusted command words are read by the shared GPU validator.
        // Only its dedicated output may be consumed as indirect commands.
        touch(*args,Use::StorageRead);
    }
    void add(Pass& p,const RenderExternal& step){
        unique(instances,step.instance);
        p.extension=modules::validate(step,data.ir,std::filesystem::absolute(dir).parent_path().parent_path(),manifests);
        for(const auto& binding:step.bindings)for(const auto& port:binding.ports){
            try{touch(port.view,accessOf(port.access));}
            catch(const std::exception& e){
                throw std::invalid_argument(step.instance+" / "+binding.id.value_or("independent")+" / "+
                                            port.name+" / "+e.what());
            }
        }
    }
    void add(Pass& p,const RenderDispatch& k){
        bool zero=std::ranges::find(k.groups,0u)!=k.groups.end();
        require(!k.indirect||!zero,k.name+" invalid indirect ceiling");
        p.first=shader(p,k.kernel,RenderStage::Compute,nullptr,k.indirect.has_value()||zero);
        commands(k.indirect,sizeof(VkDispatchIndirectCommand));
        require(!current->empty(),k.name+" no compute resources");
        if(zero)current->clear();
    }
    void add(Pass&,const RenderAcquire&){}
    void add(Pass& p,const RenderBuild& b){
        uint64_t primitives{};
        for(const auto& mesh:b.meshes){
            const auto& stream=resource(mesh.stream);
            const auto elements=mesh.indices?mesh.indices->count/4:mesh.count;
            const bool boxes=mesh.kind==RenderGeometry::Aabbs;
            require(isBuffer(stream)&&(boxes?
                    !mesh.indices&&mesh.stride>=24&&mesh.stride%8==0&&mesh.stream.first%8==0:
                    mesh.count>=3&&elements&&elements%3==0&&mesh.stride>=12&&mesh.stride%4==0)&&
                    (mesh.count-1ull)*mesh.stride+(boxes?24:12)<=mesh.stream.count,b.name+" invalid geometry stream");
            if(boxes&&stream.initial)for(uint32_t n=0;n<mesh.count;++n)for(uint32_t k=0;k<3;++k){
                auto i=(mesh.stream.first+n*mesh.stride)/4+k;
                auto lo=std::bit_cast<float>(stream.initial->at(i)),hi=std::bit_cast<float>(stream.initial->at(i+3));
                require(std::isfinite(lo)&&std::isfinite(hi)&&lo<=hi,b.name+" invalid AABB");
            }
            if(b.mode==RenderBuildMode::Fixed){
                require(stream.initial&&!mutated.contains(mesh.stream.index),b.name+" fixed geometry requires immutable vertices");
                fixed.insert(mesh.stream.index);
            }
            touch(mesh.stream,Use::BuildInput);
            if(const auto& ix=mesh.indices){
                const auto& table=resource(*ix);
                require(isBuffer(table)&&table.initial&&!mutated.contains(ix->index),b.name+" require immutable indices");
                fixed.insert(ix->index);
                const auto words=std::span(*table.initial).subspan(ix->first/4,elements);
                require(std::ranges::all_of(words,[&](auto index){return index<mesh.count;}),
                        b.name+" index outside vertex range");
                touch(*ix,Use::BuildInput);
            }
            primitives+=boxes?mesh.count:elements/3;
        }
        if(const auto& budget=b.budget){
            require(!budget->primitives||primitives<=*budget->primitives,b.name+" primitive budget");
            require(!budget->updates||b.mode==RenderBuildMode::Update,b.name+" update budget requires update mode");
        }
        std::vector<bool> used(b.meshes.size());
        p.instances.reserve(b.instances.size());
        for(const auto& item:b.instances){
            require(item.mesh<used.size(),b.name+" invalid instance mesh");
            used[item.mesh]=true;
            auto& instance=p.instances.emplace_back();
            instance.instanceCustomIndex=item.id;
            instance.mask=item.mask;
            instance.instanceShaderBindingTableRecordOffset=item.record;
            static_assert(sizeof(instance.transform)==sizeof(item.transform));
            std::memcpy(&instance.transform,item.transform.data(),sizeof(instance.transform));
            require(gpu::validTransform(instance.transform),b.name+" invalid instance transform");
        }
        require(std::ranges::find(used,false)==used.end(),b.name+" unused BLAS");
    }
    void add(Pass& p,const RenderTrace& t){
        uint32_t count=1;
        for(auto n:t.extent){
            require(n&&count<=UINT32_MAX/n,t.name+" invalid trace extent");
            count*=n;
        }
        TraceInterface layout(t);
        auto stage=[&](const RenderShader& s,RenderStage kind){
            auto* program=shader(p,s,kind,nullptr,t.indirect.has_value());
            layout.inspect(program->words,kind);
        };
        stage(t.generation,RenderStage::Generation);
        for(const auto& s:t.misses)stage(s,RenderStage::Miss);
        for(const auto& hit:t.hits){
            layout.group();
            stage(hit.closest,RenderStage::ClosestHit);
            if(hit.any)stage(*hit.any,RenderStage::AnyHit);
            if(hit.intersection)stage(*hit.intersection,RenderStage::Intersection);
        }
        for(const auto& s:t.callables)stage(s,RenderStage::Callable);
        layout.check(p,data.ir);
        commands(t.indirect,sizeof(VkTraceRaysIndirectCommandKHR));
    }
    void add(Pass& p,const RenderDraw& d){
        if(d.depth&&d.depth->bias){
            auto& b=*d.depth->bias;
            require(std::isfinite(b.constant)&&std::isfinite(b.slope),d.name+" invalid depth bias");
        }
        require(bool(d.vertex)!=bool(d.mesh),d.name+" expected one geometry stage");
        if(d.mesh){
            require(!d.vertices&&!d.instances&&!d.stream&&!d.indices&&!d.vertexOffset&&!d.firstInstance&&!d.firstVertex,
                    d.name+" mesh draw has vertex state");
            if(d.mesh->task)p.task=shader(p,*d.mesh->task,RenderStage::Task,&d);
            p.first=shader(p,d.mesh->shader,RenderStage::Mesh,&d);
            p.mesh=std::make_shared<MeshInterface>(p,d);
        }else{
            require(d.vertices&&d.instances&&d.firstInstance<=UINT32_MAX-(d.instances-1)&&
                    d.firstVertex<=UINT32_MAX-(d.vertices-1),d.name+" draw overflow");
            p.first=shader(p,*d.vertex,RenderStage::Vertex,&d);
        }
        p.second=shader(p,d.fragment,RenderStage::Fragment,&d);
        require(!d.indirect||!(d.firstVertex||d.vertexOffset||d.firstInstance),d.name+" indirect offsets");
        require(d.indices||!d.vertexOffset,d.name+" vertex offset without indices");
        if(d.stream){
            const auto& stream=*d.stream;
            const auto& view=stream.view;
            require(isBuffer(resource(view))&&stream.stride>=4&&stream.stride%4==0&&view.count%stream.stride==0,
                d.name+" invalid vertex stream");
            std::set<uint32_t> slots;
            for(const auto& a:stream.attributes){
                require(slots.insert(a.location).second&&a.location<32&&a.offset%4==0&&
                    uint64_t(a.offset)+4*a.lanes<=stream.stride,d.name+" invalid vertex attributes");
            }
            const auto rows=view.count/stream.stride;
            if(!d.indices||d.indirect)
                require(uint64_t(d.firstVertex)+d.vertices<=rows,d.name+" vertex range");
            touch(view,Use::Vertex);
        }
        if(d.indices){
            require(isBuffer(resource(*d.indices))&&(d.indirect||uint64_t(d.firstVertex)+d.vertices<=d.indices->count/4),d.name+" invalid index range");
            touch(*d.indices,Use::Index);
            if(d.stream&&!d.indirect){
                const auto& words=resource(*d.indices).initial;
                const auto rows=d.stream->view.count/d.stream->stride;
                if(words)for(uint32_t i=0;i<d.vertices;++i){
                    const int64_t row=int64_t((*words)[d.indices->first/4+d.firstVertex+i])+d.vertexOffset;
                    require(row>=0&&row<rows,d.name+" index outside vertex stream");
                }
            }
            if(d.indirect)data.storage[d.indices->index].usage|=gpu::bufferUsage(Use::StorageRead);
        }
        require(!d.drawCount||(!d.mesh&&d.indirect&&*d.drawCount),d.name+" invalid draw count");
        commands(d.indirect,d.mesh?sizeof(VkDrawMeshTasksIndirectCommandEXT):
            uint64_t(d.drawCount.value_or(1))*(d.indices?sizeof(VkDrawIndexedIndirectCommand):sizeof(VkDrawIndirectCommand)));
        auto attachment=[&](RenderSlice s,Use u,RenderLoad load,bool store,const std::optional<RenderSlice>& resolve){
            auto& r=resource(s);
            auto e=extent(r,s.mip);
            require(!isBuffer(r)&&!r.depth&&!gpu::blockTexture(formatOf(r.format))&&(r.format==RenderFormat::Depth32)==(u==Use::Depth)&&
                (d.mask?std::bit_width(d.mask)<=s.count:s.count==1),d.name+" attachment type or layer count");
            if(p.extent.width)require(p.extent.width==e.width&&p.extent.height==e.height&&p.samples==r.samples,
                                    d.name+" mismatched attachment dimensions");
            p.extent=e;p.samples=VkSampleCountFlagBits(r.samples);
            require(load!=RenderLoad::Discard||!(store||resolve)||!d.viewport,d.name+" discard needs full replacement");
            if(resolve){
                auto& dst=resource(*resolve);
                auto target=extent(dst,resolve->mip);
                require(!dst.depth&&r.samples>1&&dst.samples==1&&dst.format==r.format&&dst.semantic==r.semantic&&
                    target.width==e.width&&target.height==e.height&&resolve->count==s.count,
                    d.name+" incompatible resolve");
            }
            for(uint32_t bits=d.mask?d.mask:1;bits;bits&=bits-1){
                auto layer=uint32_t(std::countr_zero(bits));
                touch({s.index,s.mip,s.first+layer,1},u,load==RenderLoad::Load,store);
                if(resolve)touch({resolve->index,resolve->mip,resolve->first+layer,1},u);
            }
        };
        require(d.colors.size()<=p.colorFormats.size(),d.name+" too many color attachments");
        size_t location=0;
        for(const auto& c:d.colors){
            attachment(c.view,Use::Color,c.load,c.store,c.resolve);
            p.colorFormats[location++]=data.storage.at(c.view.index).format;
            require(c.load!=RenderLoad::Discard||c.blend==RenderBlend::Opaque,d.name+" blend reads discarded data");
            if(resource(c.view).format==RenderFormat::R32U)
                require(c.blend==RenderBlend::Opaque,d.name+" integer color blending");
        }
        if(d.depth){
            auto& z=*d.depth;
            require(z.load!=RenderLoad::Discard||(z.compare==RenderCompare::Always&&(z.write||!(z.store||z.resolve))),
                d.name+" test reads discarded depth");
            require(bool(z.resolve)==bool(z.resolveMode),d.name+" depth resolve mode");
            attachment(z.view,Use::Depth,z.load,z.store,z.resolve);
            p.depthFormat=data.storage.at(z.view.index).format;
        }
        require(p.extent.width,d.name+" no attachment");
        if(d.viewport){
            auto v=*d.viewport;
            require(uint64_t(v.x)+v.width<=p.extent.width&&uint64_t(v.y)+v.height<=p.extent.height,d.name+" viewport outside target");
        }
    }
    void add(Pass&,const RenderCopy& c){
        const auto& src=resource(c.source);
        const auto& dst=resource(c.target);
        const auto a=extent(src,c.source.mip),b=extent(dst,c.target.mip);
        require(c.source.index!=c.target.index&&src.format==dst.format&&src.semantic==dst.semantic&&
            c.source.count==c.target.count&&bool(src.depth)==bool(dst.depth)&&
            imageShape(src).slices(c.source.mip)==imageShape(dst).slices(c.target.mip)&&(isBuffer(src)||(a.width==b.width&&a.height==b.height&&
            (src.samples==dst.samples||(dst.samples==1&&src.semantic!=RenderSemantic::Depth)))),
            c.name+" incompatible copy");
        touch(c.source,Use::CopySrc);touch(c.target,Use::CopyDst);
    }
    void reuseSlots(){
        // All logical ranges, including initial reads, have already been
        // validated independently. Count only operations retained by liveness.
        // Treat every mip, layer and byte as live for the entire enclosing
        // interval. Readback and publication occur after the final pass.
        std::vector<gpu::Lifetime> life(data.storage.size());
        std::vector<uint32_t> order;
        for(auto& pass:data.work)for(auto& a:steps[pass.index]){
            const auto i=a.slice.index;
            auto& span=life[i];
            if(span.first==UINT32_MAX){
                span.first=pass.index;
                auto& r=data.ir.resources[i];
                if(!a.reads&&!r.external&&!r.initial&&!data.storage[i].sharedQueue)order.push_back(i);
            }
            span.last=pass.index;
        }
        if(data.ir.diagnostics&&data.ir.diagnostics->graph)data.logicalSteps=life;
        for(auto& out:data.ir.outputs)life[out.view.index].last=UINT32_MAX;
        auto shape=[&](uint32_t i){
            auto& r=data.ir.resources[i];
            return std::tuple{r.width,r.height,r.layers,r.mips,r.samples,r.depth,r.cube,r.format,r.semantic,data.storage[i].usage};
        };
        // Reuse the oldest compatible backing. Inclusive endpoints protect
        // the source and destination of one operation from aliasing.
        std::map<decltype(shape(0)),std::multimap<uint32_t,uint32_t>> endings;
        for(auto i:order){
            if(life[i].last==UINT32_MAX)continue;
            auto& available=endings[shape(i)];
            auto first=available.begin();
            auto backing=i;
            if(first!=available.end()&&first->first<life[i].first){
                data.storage[i].reuse=backing=first->second;
                available.erase(first);
            }
            available.emplace(life[i].last,backing);
        }
    }
    void compile(){
        declare();
        std::set<std::string> names;
        steps.resize(data.ir.steps.size());
        for(uint32_t i=0;i<steps.size();++i){
            current=&steps[i];
            auto& pass=data.work.emplace_back();pass.index=i;
            std::visit([&](const auto& item){
                unique(names,item.name);
                try{add(pass,item);}
                catch(const std::exception& e){throw std::invalid_argument(item.name+" / "+e.what());}
            },data.ir.steps[i].value);
        }
        // Trace observable subranges back to their defining passes. Earlier
        // writes removed by a full replacement cannot retain a dead producer.
        std::vector<std::vector<RenderSlice>> wanted(data.storage.size());
        auto use=[&](const RenderSlice& s,Use access){
            auto& store=data.storage[s.index];
            store.needed=true;
            store.mutableData|=writes(access);
            store.usage|=store.format?gpu::imageUsage(access):gpu::bufferUsage(access);
        };
        names.clear();
        for(auto& out:data.ir.outputs){
            unique(names,out.name);
            auto& s=out.view;
            const auto& r=resource(s);
            require(!r.external&&(!out.readback||r.samples==1),out.name+" invalid output");
            require(std::ranges::any_of(defined[s.index],[&](const auto& v){
                return v.mip==s.mip&&v.first<=s.first&&v.first+v.count>=s.first+s.count;
            }),out.name+" undefined output");
            if(!out.readback)data.storage[s.index].publish=true;
            cover(wanted[s.index],s);
            // A published buffer may be consumed as indices, draw arguments
            // or constants, or copied into a private new version. Only add
            // allocation flags here. The publications still remain read-only.
            if(!out.readback&&isBuffer(r)){
                for(auto usage:{Use::CopySrc,Use::Vertex,Use::Index,Use::Indirect,Use::Uniform})use(s,usage);
            }
            use(s,out.readback?Use::CopySrc:isBuffer(r)?Use::StorageRead:Use::Sample);
        }
        std::vector<bool> live(steps.size());
        for(size_t i=steps.size();i-->0;){
            for(const auto& a:steps[i])if(writes(a.use)){
                auto& refs=wanted[a.slice.index];
                if(removeRange(refs,a.slice))live[i]=true;
            }
            if(!live[i])continue;
            if(std::holds_alternative<RenderAcquire>(data.ir.steps[i].value)){
                data.importedScenes.push_back(uint32_t(i));
                live[i]=false; // The lease is acquired at the executor boundary.
                continue;
            }
            const auto& pass=data.work[i];
            if(pass.extension){
                ++data.extensionCount;
                if(pass.extension->metadata.submitted){
                    ++data.submitCount;
                    std::set<uint32_t> shared;
                    for(auto& a:steps[i])shared.insert(a.slice.index);
                    for(auto index:shared){
                        auto& r=data.storage[index];
                        require(!r.sharedQueue,"Shared resource needs one queue owner");
                        r.sharedQueue=true;
                    }
                }
                for(const auto& requirement:pass.extension->metadata.requirements){
                    data.rays.query|=requirement=="VK_KHR_ray_query";
                    data.rays.trace|=requirement=="VK_KHR_ray_tracing_pipeline";
                    data.sampledImageIndexing|=requirement=="sampledImageIndexing";
                    data.arithmetic.float16|=requirement=="shaderFloat16";
                    data.arithmetic.int16|=requirement=="shaderInt16";
                }
            }
            data.rays.query|=pass.rayQuery;
            data.sampledImageIndexing|=pass.sampledImageIndexing;
            data.images.include(pass.images);
            data.arithmetic.include(pass.arithmetic);
            if(auto* d=std::get_if<RenderDraw>(&data.ir.steps[i].value);d&&d->mesh)
                data.mesh.include({true,d->mesh->task.has_value(),bool(d->mask)});
            if(auto* t=std::get_if<RenderTrace>(&data.ir.steps[i].value)){
                data.rays.trace=true;
                data.rays.indirect|=bool(t->indirect);
            }
            // Hierarchies are opaque outputs of a previous build step. Only
            // live readers keep both that build and its geometry producer.
            for(auto& a:pass.arguments)if(a.acceleration!=UINT32_MAX)live[a.acceleration]=true;
            for(const auto& a:steps[i]){
                use(a.slice,a.use);
                if(a.reads)cover(wanted[a.slice.index],a.slice);
            }
        }
        std::erase_if(data.work,[&](const auto& p){return !live[p.index];});
        // Exact aliases need one graph dependency and one descriptor per
        // array element. Compute the dependency set once, before recording.
        for(auto& pass:data.work){
            std::set<std::tuple<uint32_t,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t,Use>> ranges;
            for(uint32_t i=0;i<pass.arguments.size();++i){
                auto& arg=pass.arguments[i];
                if(arg.type==VK_DESCRIPTOR_TYPE_SAMPLER)continue;
                const auto& s=arg.slice;
                if(arg.acceleration!=UINT32_MAX)pass.dynamic.push_back({i,UINT32_MAX});
                else if(data.ir.resources[s.index].external)pass.dynamic.push_back({i,s.index});
                arg.graphBinding=ranges.emplace(arg.acceleration,s.index,s.mip,s.levels.value_or(0),s.first,s.count,arg.use).second;
                if(arg.graphBinding)pass.roots.push_back({s.index,arg.acceleration});
            }
        }
        for(uint32_t i=0;i<data.storage.size();++i)if(data.storage[i].needed){
            auto& r=data.ir.resources[i];
            if(r.external)data.external.push_back(i);
            data.images.compressedBC|=gpu::blockTexture(data.storage[i].format);
            if(r.initial)data.storage[i].usage|=isBuffer(r)?gpu::bufferUsage(Use::CopyDst):gpu::imageUsage(Use::CopyDst);
        }
        reuseSlots();
    }
};
void validateLayout(const RenderStream& s){
    require(s.stride&&!(s.stride%4)&&s.attributes.size()<=RenderStream::max_attributes,
            "Invalid vertex layout");
    std::set<uint32_t> attributes;
    for(auto& a:s.attributes)
        require(attributes.insert(a.location).second&&a.location<32&&!(a.offset%4)&&
                uint64_t(a.offset)+4*a.lanes<=s.stride,"Invalid vertex layout");
}
}
void validateTemplates(std::span<const UnboundShader> entries,const std::filesystem::path& document){
    Plan::Data data;
    Compiler compiler{data,document.parent_path()/".studio"/"renderer"};
    compiler.host=true;
    for(const auto& [shader,stream]:entries){
        // The native API also accepts objects built without the JSON reader.
        (void)nlohmann::json(shader).get<RenderShader>();
        require(std::ranges::all_of(shader.constants,[](uint32_t value){return value==0;}),
                shader.entry+" has bound constants");
        Pass pass{};
        RenderDraw draw{};
        if(stream){
            require(shader.stage==RenderStage::Vertex,"Unexpected vertex stream");
            validateLayout(*stream);
            draw.stream=*stream;
        }
        compiler.shader(pass,shader,shader.stage,shader.stage==RenderStage::Vertex?&draw:nullptr);
    }
}
void reflectCommand(Plan::Data& data,Pass& p,const std::filesystem::path& document){
    Compiler compiler{data,document.parent_path()/".studio"/"renderer"};
    compiler.host=true;
    auto& step=data.ir.steps.at(p.index).value;
    auto checked=[&](const RenderShader& shader,RenderStage stage,const RenderDraw* draw=nullptr){
        // Apply the generated bounds to native templates before touching the module store.
        (void)nlohmann::json(shader).get<RenderShader>();
        return compiler.shader(p,shader,stage,draw);
    };
    if(auto* d=std::get_if<RenderDraw>(&step)){
        if(d->stream)validateLayout(*d->stream);
        p.first=checked(d->vertex.value(),RenderStage::Vertex,d);
        p.second=checked(d->fragment,RenderStage::Fragment,d);
    }else p.first=checked(std::get<RenderDispatch>(step).kernel,RenderStage::Compute);
    require(!p.rayQuery,"Use a renderer plan for acceleration structures");
}
Plan Plan::load(const std::filesystem::path& document){
    return fromChecked(core::Document::read(document).root().get<RendererIR>(),document);
}
Plan Plan::compile(RendererIR&& ir,const std::filesystem::path& document){
    // Native hosts don't pass through the file parser. Apply the same wire
    // bounds before semantic validation, only on cold template installation.
    return fromChecked(nlohmann::json(ir).get<RendererIR>(),document);
}
Plan Plan::fromChecked(RendererIR&& ir,const std::filesystem::path& document){
    auto data=std::make_shared<Data>();
    data->ir=std::move(ir);
    Compiler{*data,document.parent_path()/".studio"/"renderer"}.compile();
    return Plan(std::move(data));
}
const RendererIR& Plan::description()const{return data_->ir;}
std::optional<uint32_t> Plan::findInput(std::string_view name)const{
    const auto id=resolve(data_->ir.resources,name);
    require(data_->ir.resources[id].external,"Not an external port");
    if(!data_->storage[id].needed)return std::nullopt;
    return id;
}
uint32_t Plan::input(std::string_view name)const{
    const auto id=findInput(name);
    require(id.has_value(),"Not a live external port");
    return *id;
}
uint32_t Plan::output(std::string_view name)const{return resolve(data_->ir.outputs,name);}
std::span<const uint32_t> Plan::accelerationInputs()const{return data_->importedScenes;}
uint32_t Plan::accelerationInput(std::string_view name)const{
    for(auto id:data_->importedScenes)
        if(std::get<RenderAcquire>(data_->ir.steps[id].value).name==name)return id;
    throw std::invalid_argument("Unknown acceleration input "+std::string(name));
}
uint32_t Plan::workCount()const{return uint32_t(data_->work.size());}
std::string_view Plan::workName(uint32_t index)const{
    return data_->work.at(index).name(data_->ir);
}
bool Plan::sameExtensions(const Plan& other)const{return modules::same(*data_,*other.data_);}
RayRequirements Plan::rayRequirements()const{return data_->rays;}
gpu::MeshFeatures Plan::meshRequirements()const{return data_->mesh;}
gpu::ImageFeatures Plan::imageFeatures()const{return data_->images;}
gpu::ArithmeticFeatures Plan::arithmeticFeatures()const{return data_->arithmetic;}
bool Plan::requiresSampledImageIndexing()const{return data_->sampledImageIndexing;}
}
