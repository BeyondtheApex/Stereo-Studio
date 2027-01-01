#include "Execution.hpp"
#include "gpu/compute/Pipeline.hpp"
#include "Reflection.hpp"
#include "renderer/Command.hpp"
#include "gpu/Device.hpp"
#include "gpu/Allocations.hpp"
#include "gpu/graph/Outputs.hpp"
#include "gpu/compute/Draw.hpp"
#include "gpu/compute/Visibility.hpp"
#include "contracts/generated/Gpu.hpp"
#include "contracts/generated/Texels.hpp"
#include "core/Dependencies.hpp"
#include <algorithm>
#include <bit>
#include <map>
#include <set>
#include <utility>

namespace studio::gpu::compute {
namespace {
using wire::BufferAccess;
using wire::BufferKind;
using wire::BufferLife;
using wire::BufferRegion;
using wire::BufferSpec;
using wire::ComputeOp;
using Names=std::map<std::string_view,uint32_t,std::less<>>;
void require(bool ok,std::string_view why){
    if(!ok)throw std::invalid_argument(std::string(why));
}
void validateName(std::string_view name){
    auto alpha=[](char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z');};
    require(!name.empty()&&name.size()<=96&&alpha(name.front())&&std::ranges::all_of(name,[&](char c){
        return alpha(c)||(c>='0'&&c<='9')||c=='_';
    }),"Invalid compute identifier");
}
void insert(Names& map,std::string_view name,uint32_t index){
    validateName(name);
    if(!map.emplace(name,index).second)throw std::invalid_argument("Duplicate name "+std::string(name));
}
uint32_t lookup(const Names& map,std::string_view name){
    auto it=map.find(name);
    if(it==map.end())throw std::invalid_argument("Unknown reference "+std::string(name));
    return it->second;
}
uint32_t bytes(const BufferSpec& b){
    const auto total=uint64_t(b.stride)*b.capacity;
    require(b.capacity&&b.length<=b.capacity&&total<=UINT32_MAX,"Invalid length or capacity overflow");
    return uint32_t(total);
}
void validateLayout(const BufferSpec& b){
    const uint32_t total=bytes(b);
    Names fields;
    auto align=[](uint32_t n,uint32_t a){return (n+a-1)&~(a-1);};
    uint32_t stride=0,alignment=4;
    require(!b.fields.empty()&&b.fields.size()<=64,"Invalid buffer layout");
    for(const auto& f:b.fields){
        insert(fields,f.name,0);
        require(f.lanes==1||f.lanes==2||f.lanes==4,"Unsupported scalar or vector size");
        const uint32_t size=f.lanes*4;
        require(f.offset==align(stride,size),"Invalid field offset");
        alignment=std::max(alignment,size);
        stride=f.offset+size;
    }
    require(b.stride==align(stride,alignment),"Invalid array stride");
    if(b.kind!=BufferKind::Structured&&b.kind!=BufferKind::Vertex)
        require(b.stride==4&&b.fields.front().scalar==wire::BufferScalar::UInt,"Expected uint32 raw words");
    if(b.words||b.blob){
        const auto size=(b.words?b.words->size():b.blob->wordCount)*sizeof(uint32_t);
        require(size&&size<=total&&size%b.stride==0,"Invalid initial data size");
    }
}
VkBufferUsageFlags usageOf(BufferKind k){
    switch(k){
    case BufferKind::Vertex:return VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    case BufferKind::Index:return VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    case BufferKind::Dispatch:case BufferKind::Draw:case BufferKind::DrawIndexed:case BufferKind::Count:
        return VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    default:return 0;
    }
}
Owner owner(BufferLife life){
    switch(life){
    case BufferLife::Transient:return Owner::Transient;
    case BufferLife::Slot:return Owner::Slot;
    case BufferLife::Persistent:return Owner::Persistent;
    case BufferLife::History:return Owner::History;
    case BufferLife::Static:return Owner::Static;
    default:throw std::invalid_argument("External buffer needs an imported producer");
    }
}
Use storage(BufferAccess access){
    switch(access){
    case BufferAccess::Read:return Use::StorageRead;
    case BufferAccess::Write:return Use::StorageWrite;
    case BufferAccess::Update:return Use::StorageUpdate;
    }
    throw std::invalid_argument("Invalid access");
}
Groups dims(wire::GridSize size){return {size.x,size.y,size.z};}
struct ParameterRange {uint32_t input{},first{};};
using ProjectionMatrices=decltype(contract::gpu::SceneData::eyeVP);
using ProjectionMatrix=ProjectionMatrices::value_type;
static_assert(sizeof(ProjectionMatrix)==4*sizeof(glm::vec4));
struct Region {
    uint32_t index{},offset{},bytes{};
    Use use{};
    uint32_t mip{},firstLayer{},layers{};
    uint32_t projection=outputs::none;
    VkImageSubresourceRange range()const{
        return {VK_IMAGE_ASPECT_COLOR_BIT,mip,1,firstLayer,layers};
    }
    Binding bind(const std::vector<Id>& ids)const{
        if(layers)return {ids[index],use,0,VK_WHOLE_SIZE,range()};
        return {ids[index],use,offset,bytes?VkDeviceSize(bytes):VK_WHOLE_SIZE};
    }
};
struct Window {
    Region view;
    VkOffset2D xy{};
    VkExtent2D extent{};
    ImageRegion box(const std::vector<Id>& ids)const{
        return {ids[view.index],view.mip,view.firstLayer,view.layers,xy,extent};
    }
};
struct ImageMove {
    Window from,to;
    wire::ImageTransfer mode;
};
struct Allocation {
    Resources::Index index{};
    VkBufferUsageFlags usage{};
    VkImageUsageFlags imageUsage{};
    uint32_t uploadLayers{};
    std::shared_ptr<const std::vector<uint32_t>> words;
    bool once{};
};
struct Node {
    std::string name;
    ComputeOp op{};
    uint32_t source{};
    std::unique_ptr<Pipeline> pipeline;
    std::unique_ptr<ImageMove> transfer;
    uint32_t visibility{};
    std::vector<Region> bindings;
    std::vector<uint32_t> push;
    std::vector<ParameterRange> metadata;
    Groups groups{};
    bool indirect{},external{};
    uint32_t fillValue{};
};
struct Geometry {
    Region vertices,indices,commands,checked,count,checkedCount;
    uint32_t vertexCount{},indexCount{},maximum=1,stride{};
};
struct Draw {
    VkBuffer vertex{},index{};
    VkDeviceSize vertexOffset{},indexOffset{};
    std::optional<DrawGuard> guard;
    DrawCommand checked;
};
struct Slot {
    bool refreshConstants{};
    std::vector<Draw> draws;
    std::vector<Id> ids;
    std::vector<uint32_t> exposed;
    std::vector<Binding> inputs;
    std::vector<std::optional<Dispatch>> bound;
    std::vector<std::optional<Visibility>> visible;
    std::vector<ReadTicket> tickets;
};
// Cold name resolution. Device resources are declared only after every
// reference, grid and compiled shader has passed admission.
class Compiler {
    Device& device;
    const wire::ComputePlan& plan;
    const Asset& asset;
    Names buffers,images;
    std::vector<Allocation>& allocations;
    std::vector<Publications::Port>& imports;
    const Publications* catalog;
    std::vector<wire::ViewPort>& projections;
    std::vector<VisibilityLimits>& frusta;
    Region region(const BufferRegion& r,Use use){
        const auto index=lookup(buffers,r.resource);
        const auto& b=plan.buffers[index];
        auto usage=bufferUsage(use);
        uint32_t unit=use==Use::Vertex?b.stride:4;
        // The guard reads raw commands in a compute pass before execution.
        if(use==Use::Indirect)usage|=bufferUsage(Use::StorageRead);
        if(use==Use::StorageRead||use==Use::StorageWrite||use==Use::StorageUpdate){
            unit=b.stride;
            const auto& limits=device.props.limits;
            require(r.offset%limits.minStorageBufferOffsetAlignment==0,"Unaligned storage buffer range");
            require(r.bytes<=limits.maxStorageBufferRange,"Range exceeds maxStorageBufferRange");
        }
        require(r.bytes&&r.offset%unit==0&&r.bytes%unit==0&&uint64_t(r.offset)+r.bytes<=bytes(b),
                "Buffer range out of bounds or unaligned");
        allocations[index].usage|=usage;
        return {index,r.offset,r.bytes,use};
    }
    const wire::TextureSpec& texture(const Region& r)const{
        return plan.images->at(r.index-plan.buffers.size());
    }
    Region image(const wire::TextureView& v,Use use){
        const auto i=lookup(images,v.resource);
        Region result{i,0,0,use,v.mip,v.firstLayer,v.layers};
        const auto& im=texture(result);
        require(v.mip<im.mips&&v.firstLayer<im.layers&&v.layers&&v.layers<=im.layers-v.firstLayer,
                "Invalid image view");
        if(im.life==BufferLife::Static)
            require(use==Use::Sample||use==Use::CopySrc,"Cannot overwrite static image");
        allocations[i].imageUsage|=imageUsage(use);
        return result;
    }
    Window window(const wire::TextureRegion& r,Use use){
        Window out{image(r.view,use)};
        const auto& im=texture(out.view);
        auto w=std::max(1u,im.width>>r.view.mip),h=std::max(1u,im.height>>r.view.mip);
        out.extent={w,h};
        if(const auto& rect=r.pixels){
            require(rect->x<w&&rect->y<h&&rect->width&&rect->height&&
                    rect->width<=w-rect->x&&rect->height<=h-rect->y,
                    "Image rectangle out of range");
            out.xy={int32_t(rect->x),int32_t(rect->y)};
            out.extent={rect->width,rect->height};
        }
        return out;
    }
    void emit(Node& node,const wire::TextureClear& v){
        node.bindings.push_back(image(v.target,Use::CopyDst));
    }
    void emit(Node& node,const wire::TextureTransfer& v){
        const auto a=window(v.source,Use::CopySrc),b=window(v.target,Use::CopyDst);
        const auto& from=texture(a.view);
        const auto& to=texture(b.view);
        require(from.color==to.color&&a.view.layers==b.view.layers,"Incompatible image layers or color");
        // Format features, rectangles, partial writes, sample counts and
        // subresource hazards are checked again with actual graph resources.
        using enum wire::ImageTransfer;
        if(v.mode==Copy||v.mode==Resolve){
            require(from.format==to.format&&a.extent.width==b.extent.width&&a.extent.height==b.extent.height,
                    "Image transfer shape or format mismatch");
            require(v.mode==Copy?from.samples==to.samples:from.samples>1&&to.samples==1,
                    "Image transfer sample count mismatch");
        }else{
            const auto scalar=contract::texel(from.format).scalar;
            require(from.samples==1&&to.samples==1&&contract::texel(to.format).scalar==scalar&&
                    (v.mode==Nearest||scalar==wire::BufferScalar::Float),
                    "Unsupported image filter or scalar conversion");
        }
        node.transfer=std::make_unique<ImageMove>(a,b,v.mode);
    }
    void emit(Node& node,const wire::BufferFill& v){
        node.fillValue=v.value;
        node.bindings.push_back(region(v.target,Use::CopyDst));
    }
    void emit(Node& node,const wire::BufferCopy& v){
        require(v.target.bytes==v.source.bytes,"Incompatible copy lengths");
        node.bindings={region(v.source,Use::CopySrc),region(v.target,Use::CopyDst)};
    }
    void emit(Node& node,const wire::SphereVisibility& v){
        const VisibilityLimits limits{v.count,v.visible.bytes/8,v.planes.bytes/96,v.vertices,v.firstVertex,v.radius};
        const auto shape=visibilityStorage(limits);
        auto field=[&](const BufferRegion& r,Use use,VkDeviceSize extent,wire::BufferScalar scalar,
                       uint32_t lanes,BufferKind kind=BufferKind::Structured){
            const auto ref=region(r,use);
            const auto& b=plan.buffers[ref.index];
            require(b.kind==kind&&b.fields.size()==1&&b.fields[0].lanes==lanes&&
                    b.fields[0].scalar==scalar&&ref.bytes==extent,"Invalid visibility buffer");
            node.bindings.push_back(ref);
        };
        constexpr auto input=Use::StorageRead,output=Use::StorageWrite;
        using enum wire::BufferScalar;
        field(v.spheres,input,shape.spheres,Float,4);
        field(v.planes,input,shape.planes,Float,4);
        field(v.masks,output,shape.masks,UInt,1);
        field(v.blocks,output,shape.blocks,UInt,4);
        field(v.visible,output,shape.visible,UInt,2);
        field(v.command,output,shape.command,UInt,1,BufferKind::Draw);
        field(v.status,output,shape.status,UInt,1);
        node.visibility=uint32_t(frusta.size());
        frusta.push_back(limits);
    }
    void emit(Node& node,const wire::ComputeKernel& v){
        validateName(v.entry);
        std::vector<Use> accesses;
        std::vector<PortLayout> layouts;
        std::vector<StorageImage> textures;
        const auto* elements=std::get_if<wire::ElementGrid>(&v.grid.value);
        const auto* groups=std::get_if<wire::DirectGrid>(&v.grid.value);
        if(elements)node.push.push_back(elements->count);
        if(v.params)node.push.insert(node.push.end(),v.params->begin(),v.params->end());
        Names ports;
        for(const auto& port:v.ports){
            insert(ports,port.name,uint32_t(accesses.size()));
            const auto use=storage(port.access);
            require(unsigned(bool(port.image))+bool(port.region)+bool(port.view)+bool(port.publication)==1,"Expected exactly one storage source");
            if(port.view){
                require(use==Use::StorageRead,
                        "Expected one read-only view input");
                require((plan.draws&&!plan.draws->empty())||plan.palette,"View input requires a scene program");
                auto it=std::ranges::find(projections,*port.view);
                auto index=uint32_t(it-projections.begin());
                if(it==projections.end())projections.push_back(*port.view);
                node.external=true;
                node.bindings.push_back(Region{.use=use,.projection=index});
                accesses.push_back(use);
                layouts.push_back({});
                continue;
            }
            if(port.image){
                auto slice=image(*port.image,use==Use::StorageRead?Use::Sample:use);
                const auto& im=texture(slice);
                require(im.samples==1,"Resolve multisample texture before compute");
                textures.push_back({uint32_t(accesses.size()),contract::texel(im.format).format,
                                     slice.layers==1?VK_IMAGE_VIEW_TYPE_2D:VK_IMAGE_VIEW_TYPE_2D_ARRAY});
                node.bindings.push_back(slice);
                accesses.push_back(slice.use);
                layouts.push_back({nullptr,&im});
                continue;
            }
            if(port.publication){
                require(catalog&&use==Use::StorageRead,"Expected a read-only registered publication");
                const auto& request=*port.publication;
                const auto target=catalog->resolve(request.source,request.format,request.stride);
                const auto it=std::ranges::find(imports,target);
                const auto index=uint32_t(it-imports.begin());
                if(it==imports.end())imports.push_back(target);
                node.external=true;
                node.metadata.push_back({index,uint32_t(node.push.size())});
                node.push.resize(node.push.size()+4);
                node.bindings.push_back({uint32_t(allocations.size())+index,0,0,use});
                accesses.push_back(use);
                layouts.push_back({});
                continue;
            }
            require(port.region.has_value(),"Missing storage source");
            auto view=region(*port.region,use);
            const auto& b=plan.buffers[view.index];
            if(elements&&use!=Use::StorageRead){
                const auto size=uint64_t(elements->count)*b.stride;
                require(size<=view.bytes,"Element count exceeds storage capacity");
                // Only the written prefix is initialized. A zero dispatch
                // contributes no graph access at all.
                if(size&&use==Use::StorageWrite)view.bytes=uint32_t(size);
            }
            accesses.push_back(use);
            layouts.push_back({&b});
            node.bindings.push_back(view);
        }
        const auto& words=asset.code(v);
        reflect(words,v,layouts);
        const Module descriptor{words,v.entry,dims(v.threads),accesses,uint32_t(node.push.size()*4),textures};
        node.pipeline=std::make_unique<Pipeline>(device.dev,device.props.limits,descriptor);
        if(elements)node.groups=node.pipeline->groupsForElements(elements->count);
        else if(groups)node.groups=dims(groups->groups);
        else{
            const auto& indirect=std::get<wire::IndirectGrid>(v.grid.value);
            const auto& args=indirect.args;
            const auto view=region(args,Use::Indirect);
            require(plan.buffers[view.index].kind==BufferKind::Dispatch&&view.bytes==12,"Expected dispatch arguments");
            const auto target=region({indirect.checked,0,16},Use::StorageWrite);
            const auto& checked=plan.buffers[target.index];
            require(checked.kind==BufferKind::Dispatch&&checked.capacity==4&&target.index!=view.index&&
                    std::ranges::none_of(node.bindings,[&](Region b){return b.index==target.index;}),
                    "Expected dedicated checked dispatch buffer");
            node.indirect=true;
            node.groups=dims(indirect.maxGroups);
            require(std::ranges::none_of(node.groups,[](auto n){return !n;}),"Invalid indirect ceiling");
            node.bindings.push_back(view);
            node.bindings.push_back(target);
        }
    }
public:
    Region palette(const std::vector<Node>& nodes){
        const auto& out=*plan.palette;
        auto view=region(out.source,Use::StorageRead);
        const auto& b=plan.buffers[view.index];
        using contract::gpu::skinMatrixColumns;
        require(b.kind==BufferKind::Structured&&b.life==BufferLife::Slot&&!b.words&&!b.blob&&
                b.stride==sizeof(glm::mat4)&&b.fields.size()==skinMatrixColumns.size(),
                "Expected a slot of skin matrices");
        for(size_t i=0;i<b.fields.size();++i){
            const auto& f=b.fields[i];
            require(f.name==skinMatrixColumns[i]&&f.scalar==wire::BufferScalar::Float&&f.lanes==4,
                    "Invalid skin matrix column");
        }
        uint64_t total=0;
        for(const auto& actor:out.actors){
            require(actor.joints>0,"Empty palette segment");
            total+=actor.joints;
        }
        require(!view.offset&&view.bytes==bytes(b)&&b.length==b.capacity&&total==b.length,
                "Invalid skin palette range");
        // The graph also checks initialization. Reject a partial writer
        // even after a fill or a prior frame that could mask its missing rows.
        bool writer=false;
        for(const auto& n:nodes)for(const auto& v:n.bindings){
            if(v.projection!=outputs::none||v.index!=view.index||
               v.use==Use::StorageRead||v.use==Use::CopySrc)continue;
            const auto* kernel=std::get_if<wire::ComputeKernel>(&plan.steps[n.source].value);
            const auto* grid=kernel?std::get_if<wire::ElementGrid>(&kernel->grid.value):nullptr;
            require(!writer&&v.use==Use::StorageWrite&&!v.offset&&v.bytes==view.bytes&&grid&&grid->count==total,
                    "Incomplete or conflicting skin palette writer");
            writer=true;
        }
        require(writer,"Skin palette needs one complete writer");
        return view;
    }
    void geometry(std::vector<Geometry>& draws,std::vector<Region>& reads){
        if(!plan.draws)return;
        Names names;
        std::set<uint32_t> targets,sources;
        for(const auto& draw:*plan.draws){
            insert(names,draw.name,uint32_t(draws.size()));
            auto& g=draws.emplace_back();
            g.vertices=region(draw.vertices,Use::Vertex);
            const auto& layout=plan.buffers[g.vertices.index];
            using namespace contract::gpu;
            require(layout.kind==BufferKind::Vertex&&layout.stride==sizeof(SurfaceVertex)&&
                    layout.fields.size()==surfaceVertexMembers.size(),"Incompatible vertex layout");
            for(size_t i=0;i<layout.fields.size();++i){
                const auto& f=layout.fields[i];
                require(f.name==surfaceVertexMembers[i]&&f.scalar==wire::BufferScalar::Float&&f.lanes==4,
                        "Incompatible vertex field");
            }
            g.vertexCount=g.vertices.bytes/layout.stride;
            reads.push_back(g.vertices);
            if(draw.indices){
                g.indices=region(*draw.indices,Use::Index);
                const auto& index=plan.buffers[g.indices.index];
                require(index.kind==BufferKind::Index,"Expected uint32 indices");
                g.indexCount=g.indices.bytes/4;
                reads.push_back(g.indices);
                if(draw.indirect)allocations[g.indices.index].usage|=bufferUsage(Use::StorageRead);
                else{
                    const auto& data=allocations[g.indices.index].words;
                    require(index.life==BufferLife::Static&&data,"Direct indices must be immutable");
                    const auto indices=std::span(*data).subspan(g.indices.offset/4,g.indexCount);
                    require(std::ranges::all_of(indices,[&](auto i){return i<g.vertexCount;}),"Direct index out of range");
                }
            }
            if(!draw.indirect){
                require((g.indexCount?g.indexCount:g.vertexCount)%3==0,"Expected complete triangles");
                continue;
            }
            g.commands=region(draw.indirect->source,Use::Indirect);
            const auto expected=g.indexCount?BufferKind::DrawIndexed:BufferKind::Draw;
            const uint32_t size=g.indexCount?sizeof(VkDrawIndexedIndirectCommand):sizeof(VkDrawIndirectCommand);
            g.stride=size;
            if(const auto& batch=draw.indirect->batch){
                g.maximum=batch->maximum;
                g.stride=batch->stride;
                require(g.maximum&&g.maximum<=UINT32_MAX/24&&g.stride>=size&&g.stride%4==0,
                        "Invalid batch capacity or stride");
                if(const auto& count=batch->count){
                    g.count=region(count->source,Use::Indirect);
                    g.checkedCount=region({count->checked,0,8},Use::StorageWrite);
                    const auto& safe=plan.buffers[g.checkedCount.index];
                    require(g.count.bytes==4&&plan.buffers[g.count.index].kind==BufferKind::Count&&
                            safe.kind==BufferKind::Count&&safe.capacity==2&&targets.insert(g.checkedCount.index).second,
                            "Expected a count word and a dedicated 8-byte checked count");
                    sources.insert(g.count.index);
                }
            }
            const uint64_t span=uint64_t(g.maximum-1)*g.stride+size;
            require(plan.buffers[g.commands.index].kind==expected&&g.commands.bytes==span,"Invalid draw arguments");
            g.checked=region({draw.indirect->checked,0,24*g.maximum},Use::StorageWrite);
            const auto& dst=plan.buffers[g.checked.index];
            require(dst.kind==expected&&dst.capacity==6*g.maximum&&targets.insert(g.checked.index).second,
                    "Draws need unique checked command buffers of 24 bytes per command");
            sources.insert(g.commands.index);
        }
        for(auto t:targets)require(!sources.contains(t),"Draw checks cannot overwrite a command source");
        // A graphics pass can consume several draws with shared vertex and
        // index windows. Declare each byte at most once without covering gaps.
        std::ranges::sort(reads,[](Region a,Region b){
            return std::pair{a.index,a.offset}<std::pair{b.index,b.offset};
        });
        size_t used=0;
        for(auto view:reads){
            if(used){
                auto& prev=reads[used-1];
                if(prev.index==view.index&&prev.offset+prev.bytes>=view.offset){
                    require(prev.use==view.use,"Conflicting geometry usages");
                    prev.bytes=std::max(prev.bytes,view.offset+view.bytes-prev.offset);
                    continue;
                }
            }
            reads[used++]=view;
        }
        reads.resize(used);
    }
    Compiler(Device& d,const Asset& source,std::vector<Allocation>& a,std::vector<Publications::Port>& inputs,
             std::vector<wire::ViewPort>& views,std::vector<VisibilityLimits>& culling,const Publications* publications)
        :device(d),plan(source.plan()),asset(source),allocations(a),imports(inputs),catalog(publications),projections(views),frusta(culling){
        const auto& p=plan;
        require(p.version==wire::ComputePlanVersion&&!p.steps.empty()&&
                (!p.buffers.empty()||(p.images&&!p.images->empty())),"Invalid compute plan");
        for(const auto& b:p.buffers){
            insert(buffers,b.name,uint32_t(allocations.size()));
            validateLayout(b);
            auto& alloc=allocations.emplace_back();
            alloc.usage=usageOf(b.kind);
            alloc.words=asset.initial(b);
            if(b.life==BufferLife::Static)
                require(alloc.words&&alloc.words->size()*4==bytes(b),"Static buffers require complete initial data");
            if(alloc.words){
                alloc.usage|=bufferUsage(Use::CopyDst);
                alloc.once=b.life==BufferLife::Persistent||b.life==BufferLife::Static||b.life==BufferLife::History;
            }
        }
        if(p.images)for(const auto& im:*p.images){
            insert(images,im.name,uint32_t(allocations.size()));
            require(!buffers.contains(im.name),"Duplicate resource name");
            require(im.width&&im.height&&im.width<=INT32_MAX&&im.height<=INT32_MAX&&im.layers&&
                    im.mips&&im.mips<=std::bit_width(std::max(im.width,im.height))&&
                    (im.samples==1||im.mips==1),"Invalid image shape");
            const auto texel=contract::texel(im.format);
            require(im.color==wire::TexelColor::Data||texel.lanes==4,"Expected color channels");
            auto& a=allocations.emplace_back();
            a.words=asset.initial(im);
            require(im.life!=BufferLife::Static||(a.words&&im.mips==1),"Static image needs complete upload");
            if(a.words){
                const auto n=a.words->size()*sizeof(uint32_t);
                const auto plane=uint64_t(im.width)*im.height;
                require(im.samples==1&&plane<=n/texel.bytes/im.layers&&plane*im.layers*texel.bytes==n,
                        "Invalid initial base mip size");
                a.uploadLayers=im.layers;
                a.imageUsage|=imageUsage(Use::CopyDst);
                a.once=im.life==BufferLife::Persistent||im.life==BufferLife::Static||im.life==BufferLife::History;
            }
        }
    }
    void compile(std::vector<Node>& nodes,std::vector<Window>& readbacks){
        core::Dependencies dependencies;
        Names steps,outputs;
        for(const auto& s:plan.steps)std::visit([&](const auto& v){
            insert(steps,v.name,dependencies.add(v.name));
        },s.value);
        for(uint32_t i=0;i<plan.steps.size();++i)std::visit([&](const auto& v){
            if(v.after)for(const auto& name:*v.after)dependencies.depends(i,lookup(steps,name));
        },plan.steps[i].value);
        for(auto id:dependencies.order())std::visit([&](const auto& v){
            auto& node=nodes.emplace_back();
            node.source=id;
            node.name=v.name;
            node.op=v.op;
            try{emit(node,v);}
            catch(const std::exception& e){
                throw std::invalid_argument("Compute node "+node.name+": "+e.what());
            }
        },plan.steps[id].value);
        if(plan.readbacks)for(const auto& request:*plan.readbacks){
            insert(outputs,request.name,uint32_t(readbacks.size()));
            require(bool(request.source)!=bool(request.image),"Expected one readback source");
            if(request.image){
                const auto box=window(*request.image,Use::CopySrc);
                require(texture(box.view).samples==1,"Resolve multisample image before readback");
                readbacks.push_back(box);
            }else readbacks.push_back({region(*request.source,Use::CopySrc)});
        }
    }
};
}
struct Execution::State {
    std::vector<Allocation> allocations;
    std::vector<Publications::Port> imports;
    std::vector<wire::ViewPort> projections;
    VkDeviceSize alignment{};
    std::vector<Node> nodes;
    std::vector<Window> readbacks;
    std::vector<Geometry> draws;
    std::vector<Region> graphicsReads;
    Region palette;
    std::vector<VkDescriptorBufferInfo> palettes;
    std::optional<DrawValidator> drawValidator;
    std::vector<VisibilityLimits> frusta;
    std::optional<VisibilityKernels> visibilityKernels;
    std::vector<Slot> slots;
    std::optional<IndirectValidator> validator;
    // Destroy first so pending fences retire before the per-slot descriptors
    // and their pipelines are released on early teardown.
    Resources resources;
    State(Device& device,const Asset& asset,uint32_t count,const Publications* catalog)
        :slots(count),resources(device,count){
        const auto& plan=asset.plan();
        alignment=device.props.limits.minStorageBufferOffsetAlignment;
        Compiler compiler(device,asset,allocations,imports,projections,frusta,catalog);
        compiler.compile(nodes,readbacks);
        if(!frusta.empty())visibilityKernels.emplace(device.dev,device.props.limits);
        compiler.geometry(draws,graphicsReads);
        // Only the final graphics windows and the guard's outputs can be
        // retained. Raw indirect commands, counts and inputs never escape.
        for(const auto& r:graphicsReads)allocations[r.index].usage|=bufferUsage(Use::CopySrc);
        for(const auto& draw:draws)if(draw.commands.bytes){
            allocations[draw.checked.index].usage|=bufferUsage(Use::CopySrc);
            if(draw.count.bytes)allocations[draw.checkedCount.index].usage|=bufferUsage(Use::CopySrc);
        }
        if(plan.palette){
            palette=compiler.palette(nodes);
            palettes.resize(count);
        }
        if(std::ranges::any_of(draws,[](const auto& g){return g.commands.bytes!=0;}))
            drawValidator.emplace(device.dev,device.props.limits,device.drawFeatures);
        for(uint32_t i=0;i<allocations.size();++i){
            auto& a=allocations[i];
            if(i>=plan.buffers.size()){
                const auto& im=plan.images->at(i-plan.buffers.size());
                require(a.imageUsage!=0,"Unused compute image");
                a.index=resources.image({im.width,im.height},contract::texel(im.format).format,a.imageUsage,
                                        im.layers,im.mips,VkSampleCountFlagBits(im.samples),owner(im.life),im.name);
                continue;
            }
            const auto& b=plan.buffers[i];
            require(a.usage!=0,"Unused compute buffer");
            a.index=resources.buffer(bytes(b),a.usage,owner(b.life),b.name);
        }
        size_t largest=0;
        for(auto& n:nodes){
            largest=std::max(largest,n.bindings.size());
            if(n.indirect&&!validator)validator.emplace(device.dev,device.props.limits);
        }
        for(auto& s:slots){
            s.draws.resize(draws.size());
            s.bound.resize(nodes.size());
            s.visible.resize(frusta.size());
            s.ids.resize(allocations.size()+imports.size());
            s.exposed.resize(imports.size());
            s.inputs.reserve(largest);
            s.tickets.reserve(readbacks.size());
        }
    }
    void geometry(Graph& graph,Slot& s){
        for(size_t i=0;i<draws.size();++i){
            const auto& g=draws[i];
            auto& draw=s.draws[i];
            const auto vertices=graph.resolve(g.vertices.bind(s.ids));
            draw.vertex=vertices.handle;
            draw.vertexOffset=vertices.offset;
            std::optional<Binding> index;
            if(g.indexCount){
                index=g.indices.bind(s.ids);
                const auto view=graph.resolve(*index);
                draw.index=view.handle;
                draw.indexOffset=view.offset;
            }
            if(!g.commands.bytes)continue;
            std::array<Binding,5> inputs{g.commands.bind(s.ids),g.checked.bind(s.ids)};
            size_t used=2;
            if(index)inputs[used++]=*index;
            DrawBatch batch{g.maximum,g.stride};
            if(g.count.bytes){
                inputs[used++]=g.count.bind(s.ids);
                inputs[used++]=g.checkedCount.bind(s.ids);
                batch.count=inputs[used-2];
                batch.checkedCount=inputs[used-1];
            }
            // One instance per command until the surface has an instance input.
            if(!draw.guard)draw.guard.emplace(*drawValidator,graph,inputs[0],inputs[1],
                                              DrawLimits{g.vertexCount,1},index,batch);
            draw.checked=draw.guard->add(graph,std::span(inputs).first(used));
        }
    }
    void add(Graph& graph,uint32_t slot,bool capture,const Publications* inputs,
             std::span<const Projection> views,Id probe={}){
        auto& s=slots.at(slot);
        try{
            require(probe||projections.size()==views.size(),"No current presentation for view port");
            if(s.refreshConstants){
                for(size_t i=0;i<nodes.size();++i)
                    if(s.bound[i]&&!nodes[i].push.empty())s.bound[i]->constants(graph,resources,nodes[i].push);
                s.refreshConstants=false;
            }
            s.tickets.clear();
            for(size_t i=0;i<imports.size();++i){
                require(probe||inputs,"Missing input publications");
                if(probe){
                    s.ids[allocations.size()+i]=probe;
                    s.exposed[i]=uint32_t(sizeof(ProjectionMatrix));
                    continue;
                }
                const auto& input=inputs->read(graph,imports[i]);
                s.ids[allocations.size()+i]=input.id;
                // Bind only the published prefix, never a later extension
                // (e.g. sleeve controls following the morph coefficients).
                s.exposed[i]=std::max(4u,uint32_t(input.rows.firstByte+input.rows.bytes()));
            }
            for(size_t i=0;i<allocations.size();++i){
                const auto& a=allocations[i];
                s.ids[i]=resources.bind(a.index);
                if(a.words&&(!a.once||resources.needsInitialization(a.index))){
                    const auto data=std::as_bytes(std::span(*a.words));
                    if(a.uploadLayers)resources.uploadImage({s.ids[i],0,0,a.uploadLayers},data);
                    else resources.upload(s.ids[i],data);
                }
            }
            for(size_t i=0;i<nodes.size();++i){
                auto& n=nodes[i];
                const auto& b=n.bindings;
                switch(n.op){
                case ComputeOp::Fill:
                    resources.fill(s.ids[b[0].index],n.fillValue,b[0].offset,b[0].bytes);
                    break;
                case ComputeOp::Copy:
                    resources.copy(s.ids[b[0].index],s.ids[b[1].index],b[0].bytes,b[0].offset,b[1].offset);
                    break;
                case ComputeOp::Visibility:{
                    const VisibilityBindings fields{b[0].bind(s.ids),b[1].bind(s.ids),b[2].bind(s.ids),
                                                    b[3].bind(s.ids),b[4].bind(s.ids),b[5].bind(s.ids),b[6].bind(s.ids)};
                    auto& cull=s.visible[n.visibility];
                    if(!cull)cull.emplace(*visibilityKernels,graph,fields,frusta[n.visibility]);
                    cull->add(graph,fields);
                    break;
                }
                case ComputeOp::ClearImage:
                    resources.clearColor(s.ids[b[0].index],{},b[0].range());
                    break;
                case ComputeOp::TransferImage:{
                    const auto& op=*n.transfer;
                    const auto src=op.from.box(s.ids),dst=op.to.box(s.ids);
                    switch(op.mode){
                    case wire::ImageTransfer::Copy:resources.copyImage(src,dst);break;
                    case wire::ImageTransfer::Nearest:resources.blitImage(src,dst,VK_FILTER_NEAREST);break;
                    case wire::ImageTransfer::Linear:resources.blitImage(src,dst,VK_FILTER_LINEAR);break;
                    case wire::ImageTransfer::Resolve:resources.resolveImage(src,dst);break;
                    }
                    break;
                }
                case ComputeOp::Kernel:{
                    s.inputs.clear();
                    for(const auto& v:b){
                        if(v.projection==outputs::none){
                            auto input=v.bind(s.ids);
                            if(v.index>=allocations.size())input.bytes=s.exposed[v.index-allocations.size()];
                            s.inputs.push_back(input);
                        }
                        else if(probe)s.inputs.push_back({probe,Use::StorageRead,0,sizeof(ProjectionMatrix)});
                        else s.inputs.push_back(views[v.projection].matrix);
                    }
                    // Patch only the row metadata for this binding. The dispatch
                    // owns its constants until its slot has retired.
                    if(!probe)for(auto ref:n.metadata){
                        const auto& input=inputs->read(graph,imports[ref.input]);
                        auto* out=n.push.data()+ref.first;
                        out[0]=input.rows.firstByte;
                        out[1]=input.rows.strideBytes;
                        out[2]=input.rows.count;
                        out[3]=input.statusByte;
                    }
                    auto& dispatch=s.bound[i];
                    if(!dispatch){
                        const auto all=std::span<const Binding>(s.inputs);
                        Resources* owner=&resources;
                        if(n.indirect)dispatch.emplace(*n.pipeline,graph,all.first(all.size()-2),n.push,
                                                       *validator,all[all.size()-2],all.back(),n.groups,owner);
                        else dispatch.emplace(*n.pipeline,graph,all,n.push,n.groups,owner);
                    }else if(n.external){
                        dispatch->rebind(graph,s.inputs,resources);
                        if(!n.metadata.empty())dispatch->constants(graph,resources,n.push);
                    }
                    if(n.external)dispatch->add(graph,n.name.c_str());
                    else dispatch->add(graph,n.name.c_str(),s.inputs);
                    break;
                }}
            }
            geometry(graph,s);
            if(capture)for(const auto& w:readbacks){
                const auto& r=w.view;
                s.tickets.push_back(r.layers?resources.readImage(w.box(s.ids)):
                                              resources.readback(s.ids[r.index],r.bytes,r.offset));
            }
        }catch(...){
            resources.cancel();
            throw;
        }
    }
};
Execution::Execution(Device& device,const Asset& asset,uint32_t slots,const Publications* catalog)
    :state(std::make_unique<State>(device,asset,slots,catalog)){}
std::span<const Publications::Port> Execution::ports()const noexcept{return state->imports;}
Execution::~Execution()=default;
std::span<const VkDescriptorBufferInfo> Execution::paletteSlots()const noexcept{return state->palettes;}
Binding Execution::palette(uint32_t slot)const{
    if(!state->palette.bytes)throw std::logic_error("No computed palette");
    return state->palette.bind(state->slots.at(slot).ids);
}
std::vector<Execution::Projection> Execution::projections(const outputs::Plan& plan)const{
    std::vector<Projection> result;
    result.reserve(state->projections.size());
    for(const auto& port:state->projections){
        auto p=std::ranges::find(plan.pipelines,port.pipeline,&outputs::Pipeline::name);
        const auto label=port.pipeline+"."+port.view;
        require(p!=plan.pipelines.end(),"Unknown scene pipeline "+label);
        auto v=std::ranges::find(p->views,port.view,&outputs::View::name);
        require(v!=p->views.end(),"Unknown scene view "+label);
        const auto [batch,lane]=v->where;
        require(p->schedule.clock==wire::RenderClock::Display&&p->schedule.snapshot==wire::SnapshotPolicy::Current&&
                (plan.foreground&outputs::bit(plan.batches.at(batch).pipeline)),"Expected an active current display view "+label);
        require(lane<std::tuple_size_v<ProjectionMatrices>,"View lane outside the scene layout");
        // Keep the matrix last in the descriptor. No lane constant or extra
        // host transfer, even when the device needs an aligned prefix.
        const auto offset=offsetof(contract::gpu::SceneData,eyeVP)+lane*sizeof(ProjectionMatrix);
        const auto prefix=offset%state->alignment;
        require(!(prefix%sizeof(glm::vec4)),"Misaligned projection columns");
        result.push_back({batch,{{},Use::StorageRead,offset-prefix,prefix+sizeof(ProjectionMatrix)}});
    }
    return result;
}
Resources& Execution::begin(Graph& graph,uint32_t slot){
    state->resources.begin(graph,slot);
    return state->resources;
}
void Execution::append(Graph& g,uint32_t slot,bool capture,const Publications* inputs,
                       std::span<const Projection> views){
    state->add(g,slot,capture,inputs,views);
}
void Execution::add(Graph& g,uint32_t slot,bool capture,const Publications* inputs,
                    std::span<const Projection> views){
    add(g,slot,capture,inputs,views,[](Resources&){});
}
bool Execution::constants(const Asset& previous,const Asset& next){
    const auto& current=next.plan();
    if(!constantsOnly(previous.plan(),current))return false;
    // All checks precede mutation. No change to descriptor sets, allocations,
    // resource initialization, in-flight slots, or simulation time.
    for(auto& n:state->nodes)if(n.op==ComputeOp::Kernel){
        const auto& k=std::get<wire::ComputeKernel>(current.steps[n.source].value);
        if(k.params)std::ranges::copy(*k.params,n.push.begin()+std::holds_alternative<wire::ElementGrid>(k.grid.value));
    }
    for(auto& s:state->slots)s.refreshConstants=true;
    return true;
}
void Execution::prepare(Device& device){
    Graph graph(device.graphQueue());
    std::vector<Binding> uses;
    // Only the shape of an imported SSBO is needed to preflight the graph.
    // This short-lived view never reaches vkQueueSubmit. Drop any descriptors
    // referencing it before destruction. Live slots bind a real publication.
    Buffer check;
    if(!state->imports.empty()||!state->projections.empty())
        check=device.buffer(sizeof(ProjectionMatrix),
                            bufferUsage(Use::StorageRead));
    const ByteRange initialized{0,check.bytes};
    for(uint32_t i=0;i<state->slots.size();++i){
        graph.reset();
        Id probe;
        if(check.handle){
            probe=graph.buffer("Scene descriptor preflight",
                {check.handle,0,check.bytes,check.usage,std::span(&initialized,1)},Owner::Static);
        }
        begin(graph,i);
        state->add(graph,i,false,nullptr,{},probe);
        try{
            uses.clear();
            if(state->palette.bytes){
                const auto input=palette(i);
                const auto v=graph.resolve(input);
                state->palettes[i]={v.handle,v.offset,v.bytes};
                graph.task("Skin palette",Kind::Compute,{input},[](VkCommandBuffer){});
            }
            graphics(i,uses);
            if(!uses.empty())graph.task("Surface inputs",Kind::Graphics,uses,[](VkCommandBuffer){});
            if(!graph.tasks().empty())graph.compile();
        }catch(...){cancel();throw;}
        cancel();
        if(probe)for(size_t n=0;n<state->nodes.size();++n)
            if(state->nodes[n].external)state->slots[i].bound[n].reset();
    }
}
void Execution::graphics(uint32_t slot,std::vector<Binding>& uses)const{
    const auto& s=state->slots.at(slot);
    for(auto view:state->graphicsReads)uses.push_back(view.bind(s.ids));
    // Static index windows have already been merged with shared readers.
    // Each checked command and count range has a unique target allocation.
    for(const auto& draw:s.draws)if(draw.guard)
        draw.checked.reads([&](Binding b){if(b.use!=Use::Index)uses.push_back(b);});
}
static void issue(VkCommandBuffer cmd,VkBuffer vertices,VkDeviceSize vertexOffset,
                  VkBuffer indices,VkDeviceSize indexOffset,const DrawPacket& checked,
                  uint32_t vertexCount,uint32_t indexCount){
    render::Draw::vertices(cmd,vertices,vertexOffset);
    if(checked)checked.record(cmd);
    else if(indexCount){
        render::Draw::indices(cmd,indices,indexOffset);
        render::Draw{indexCount}.record(cmd,true);
    }else render::Draw{vertexCount}.record(cmd);
}
uint32_t Execution::draw(VkCommandBuffer cmd,uint32_t slot)const{
    const auto& s=state->slots.at(slot);
    for(size_t i=0;i<s.draws.size();++i){
        const auto& draw=s.draws[i];
        const auto& g=state->draws[i];
        issue(cmd,draw.vertex,draw.vertexOffset,draw.index,draw.indexOffset,draw.checked,g.vertexCount,g.indexCount);
    }
    return uint32_t(s.draws.size());
}
struct FrozenGeometry::Data {
    struct Window {Region from;Resources::Index index;};
    struct Item {
        VkBuffer vertex{},index{};
        VkDeviceSize vertexOffset{},indexOffset{};
        DrawPacket indirect;
        uint32_t vertexCount{},indexCount{};
    };
    std::vector<Window> windows;
    std::vector<Item> items;
    VkDeviceSize storage{},copied{};
};
FrozenGeometry::FrozenGeometry(const Device& device,Resources& pool,const Execution& source)
    :data(std::make_unique<Data>()){
    const auto& plan=*source.state;
    auto declare=[&](Region r){
        const auto usage=bufferUsage(r.use)|bufferUsage(Use::CopyDst);
        data->storage+=allocation::bytes(device,allocation::bufferInfo(r.bytes,usage));
        data->copied+=r.bytes;
        data->windows.push_back({r,pool.buffer(r.bytes,usage,Owner::Static,"Retained draw inputs")});
    };
    // Already sorted and coalesced by the scene compiler. No gaps or
    // repeated copies when two draws use parts of one geometry stream.
    for(const auto& r:plan.graphicsReads)declare(r);
    for(const auto& draw:plan.draws)if(draw.commands.bytes){
        declare({draw.checked.index,0,draw.checked.bytes,Use::Indirect});
        if(draw.count.bytes)declare({draw.checkedCount.index,0,4,Use::Indirect});
    }
    data->items.reserve(plan.draws.size());
}
FrozenGeometry::~FrozenGeometry()=default;
VkDeviceSize FrozenGeometry::copyBytes()const noexcept{return data->copied;}
VkDeviceSize FrozenGeometry::storageBytes()const noexcept{return data->storage;}
void FrozenGeometry::capture(Graph& graph,Resources& pool,const Execution& source,uint32_t slot){
    const auto& plan=*source.state;
    const auto& live=plan.slots.at(slot);
    require(data->items.empty()&&!live.draws.empty(),"Invalid geometry capture");
    DrawCopies copies(graph);
    for(const auto& w:data->windows)
        copies.copy(pool,w.from.bind(live.ids),pool.bind(w.index));
    for(size_t i=0;i<live.draws.size();++i){
        auto& item=data->items.emplace_back();
        const auto& g=plan.draws[i];
        const auto v=copies.resolve(g.vertices.bind(live.ids));
        item.vertex=v.handle;item.vertexOffset=v.offset;
        item.vertexCount=g.vertexCount;item.indexCount=g.indexCount;
        if(g.commands.bytes)item.indirect=copies.retain(live.draws[i].checked);
        else if(g.indexCount){
            const auto indices=copies.resolve(g.indices.bind(live.ids));
            item.index=indices.handle;item.indexOffset=indices.offset;
        }
    }
}
void FrozenGeometry::graphics(Resources& pool,std::vector<Binding>& uses)const{
    require(!data->items.empty(),"Geometry snapshot was not captured");
    for(const auto& w:data->windows)uses.push_back({pool.bind(w.index),w.from.use});
}
uint32_t FrozenGeometry::draw(VkCommandBuffer cmd)const{
    for(const auto& d:data->items)
        issue(cmd,d.vertex,d.vertexOffset,d.index,d.indexOffset,d.indirect,d.vertexCount,d.indexCount);
    return uint32_t(data->items.size());
}
void Execution::submitted(TimelinePoint point){state->resources.submitted(point);}
bool Execution::retire(uint32_t slot){return state->resources.retire(slot);}
void Execution::cancel(){state->resources.cancel();}
std::span<const std::byte> Execution::result(uint32_t slot,uint32_t index)const{
    return state->resources.read(state->slots.at(slot).tickets.at(index));
}
const ResourceStats& Execution::stats()const noexcept{return state->resources.stats();}
}
