#include "CharacterSource.hpp"
#include "CharacterImage.hpp"
#include "CharacterUpload.hpp"
#include "SkinBatch.hpp"
#include "gpu/graph/Resources.hpp"
#include <nlohmann/json.hpp>
#include <map>

namespace studio::bridge {
namespace {
using SceneData=contract::gpu::SceneData;
using json=nlohmann::json;
using Material=CharacterMaterial;
using Streams=SkinStreams::Ranges;
using Input=render::Input;
constexpr auto storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
struct Texture {
    std::string name;
    uint32_t index{};
    bool srgb{};
};
struct Prepared {
    SkinUpload asset;
    std::vector<CharacterImage> decoded;
    std::map<std::pair<int,bool>,Texture> maps;
    Streams groups;
    Prepared(CastView actors,const VkPhysicalDeviceLimits& limits){
        asset.plan(actors,limits);
        if(asset.groups.empty())groups.zero(sizeof(SkinStreams::Group));
        else groups.add(asset.groups);
        if(!asset.deltas.bytes)asset.deltas.zero(sizeof(CharacterDelta));
        if(!asset.corrections.bytes)asset.corrections.zero(sizeof(CharacterSkinOverride));
        decoded.resize(asset.textures.size());
        size_t admitted{};
        auto add=[&](int index,bool srgb){
            if(index<0)return;
            decoded.at(index).admit(*asset.textures.at(index),admitted);
            Texture t{(srgb?"base":"data")+std::to_string(index),uint32_t(index),srgb};
            maps.try_emplace({index,srgb},std::move(t));
        };
        for(auto& m:asset.materials){
            add(m.baseColorTexture,true);
            add(m.normalTexture,false);
            add(m.metallicRoughnessTexture,false);
        }
    }
    size_t paletteBytes()const{return size_t(asset.layout.joints)*sizeof(glm::mat4);}
    size_t weightBytes()const{return size_t(std::max(1u,asset.layout.channels))*sizeof(float);}
    template<class F>void streams(F f)const{
        f("rest",asset.rest,storage);
        f("indices",asset.indices,VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        f("shapeRows",asset.shapes,storage);
        f("shapeDeltas",asset.deltas,storage);
        f("correctedSkin",asset.corrections,storage);
        f("batches",groups,storage);
    }
    std::map<std::string,uint32_t> bind(const render::Plan& plan,std::string_view prefix,MotionProviders providers)const{
        std::map<std::string,uint32_t> ports;
        const auto root=std::string(prefix)+".";
        const auto& ir=plan.description();
        const auto* skin=[&]()->const wire::RenderDispatch*{
            for(auto& step:ir.steps)if(auto* dispatch=std::get_if<wire::RenderDispatch>(&step.value))
                if(dispatch->name==root+"skin")return dispatch;
            return nullptr;
        }();
        ensure(skin,"Missing character dispatch "+root+"skin");
        auto stream=[&](std::string_view name,size_t bytes,bool delegated=false){
            const auto id=root+std::string(name=="skinned"?"vertices":name);
            if(name=="indices"){
                const auto index=plan.input(id);
                const auto& desc=ir.resources.at(index);
                ensure(desc.format==wire::RenderFormat::Buffer&&desc.width==bytes,"Incompatible character stream "+id);
                ports.emplace(name,index);
                return;
            }
            // Plan has checked these argument names against shader reflection.
            // A matching resource name alone cannot authorize a substitution.
            const auto& args=skin->kernel.args;
            auto arg=std::ranges::find(args,name,&wire::RenderArgument::name);
            ensure(arg!=args.end()&&arg->view&&arg->view->first==0&&arg->view->count==bytes,
                   "Incompatible character stream "+id);
            const auto& desc=ir.resources.at(arg->view->index);
            ensure(desc.name==id&&desc.format==wire::RenderFormat::Buffer&&desc.width==bytes,
                   "Incompatible character stream "+id);
            if(name=="skinned"){
                ensure(!desc.external&&arg->access==wire::RenderAccess::Write,"Invalid skin output "+id);
                return;
            }
            ensure(arg->access==(name=="world"?wire::RenderAccess::Uniform:wire::RenderAccess::Read),
                   "Invalid character stream access "+id);
            if(!desc.external){
                ensure(name=="jointWorld"||name=="shapeWeights","Character source requires an external stream "+id);
                return;
            }
            const auto index=plan.input(id);
            if(!delegated)ports.emplace(name,index);
        };
        stream("world",sizeof(SceneData));
        stream("jointWorld",paletteBytes(),providers.jointWorld);
        stream("shapeWeights",weightBytes(),providers.shapeWeights);
        stream("skinned",size_t(asset.layout.vertices)*sizeof(contract::gpu::SurfaceVertex));
        ensure(!skin->indirect&&skin->groups==std::array<uint32_t,3>{asset.layout.groups,1,1},
               "Incompatible character dispatch "+root+"skin");
        streams([&](auto name,const Streams& data,auto){stream(name,data.bytes);});
        for(auto& [key,t]:maps){
            const auto& image=decoded.at(t.index);
            auto live=plan.findInput(root+t.name);
            if(!live)continue;
            const auto& desc=plan.description().resources.at(*live);
            ensure(desc.format==(t.srgb?wire::RenderFormat::SRGB8:wire::RenderFormat::R8G8B8A8)&&
                   desc.width==uint32_t(image.w)&&desc.height==uint32_t(image.h)&&
                   desc.semantic==(t.srgb?wire::RenderSemantic::Linear:wire::RenderSemantic::Data)&&
                   desc.mips==std::bit_width(std::max(desc.width,desc.height))&&desc.layers==1&&desc.samples==1,
                   "Incompatible character map "+desc.name);
            ports.emplace(t.name,*live);
        }
        return ports;
    }
    json material(const Material& m)const{
        const auto mode=m.alphaMode;
        const auto& c=m.baseColor;
        json slot{{"name",m.name},{"base",{c.r,c.g,c.b,c.a}},{"roughness",m.roughness},{"metallic",m.metallic},
            {"normalScale",m.normalScale},{"doubleSided",m.doubleSided},
            {"mode",mode==Material::AlphaMode::Opaque?"opaque":mode==Material::AlphaMode::Mask?"clip":"alpha"}};
        if(mode==Material::AlphaMode::Mask)slot["cutoff"]=m.alphaCutoff;
        auto set=[&](const char* role,int index,bool srgb){
            if(index<0)return;
            const auto& map=maps.at({index,srgb});
            const auto& info=decoded.at(index);
            slot[role]={{"port",map.name},{"width",info.w},{"height",info.h},
                {"mips",std::bit_width(uint32_t(std::max(info.w,info.h)))}};
        };
        set("baseMap",m.baseColorTexture,true);
        set("normalMap",m.normalTexture,false);
        set("packedMap",m.metallicRoughnessTexture,false);
        return slot;
    }
};

Input bufferInput(uint32_t port,const Buffer& b,const gpu::Producer& from,std::shared_ptr<const void> lease){
    return {port,{b.handle,0,b.bytes,b.usage,{},b.identity,b.concurrent},from,std::move(lease)};
}

struct Animated {
    Buffer world,palette,weights;
    uint32_t installed=UINT32_MAX;
};
}

static Prepared inspect(CastView actors){
    // No device or physics host is required to inspect a cold asset. Real
    // limits are rechecked by the producer before any allocation is published.
    VkPhysicalDeviceLimits limits{};
    limits.maxStorageBufferRange=limits.maxComputeWorkGroupCount[0]=UINT32_MAX;
    return Prepared(actors,limits);
}
std::vector<uint32_t> characterPorts(const render::Plan& plan,std::string_view prefix,CastView actors,MotionProviders providers){
    std::vector<uint32_t> ids;
    for(const auto& [name,id]:inspect(actors).bind(plan,prefix,providers))ids.push_back(id);
    return ids;
}
std::string characterLayout(CastView actors){
    const auto input=inspect(actors);
    const auto& asset=input.asset;
    json bytes{{"world",sizeof(SceneData)},{"jointWorld",input.paletteBytes()},{"shapeWeights",input.weightBytes()}};
    input.streams([&](auto name,const Streams& stream,auto){bytes[name]=stream.bytes;});
    json meshes=json::array(),slots=json::array();
    size_t cursor{};
    for(auto& actor:actors){
        json sections=json::array();
        for(size_t i=0;i<actor.character->primitives().size();i++){
            const auto& s=asset.layout.draws.at(cursor++);
            // The scene adapter reserves zero for the static stage.
            sections.push_back({{"slot",s.material-1},{"first",s.first},{"count",s.count},{"offset",s.vertexBase}});
        }
        meshes.push_back({{"vertices",actor.character->vertices().size()},{"parts",std::move(sections)}});
    }
    for(auto& m:asset.materials)slots.push_back(input.material(m));
    return json{{"version",1},{"groups",asset.layout.groups},{"actors",std::move(meshes)},
        {"bytes",std::move(bytes)},{"materials",std::move(slots)}}.dump(2);
}

struct CharacterSource::State {
    Device& device;
    // The spans below point into these immutable imports and the owned
    // dispatch table. A new cast never stores pointers into an old State.
    std::vector<Character::Imported> imports;
    std::vector<SkinStreams::Group> groups;
    struct ColdPage {size_t slot;Streams bytes;};
    std::map<std::string,ColdPage> assets;
    SkinLayout layout;
    animation::Publisher publisher;
    std::vector<Input> fixed;
    std::vector<std::shared_ptr<Animated>> pages;
    uint32_t world{};
    std::optional<uint32_t> palette,weights;
    CharacterTransfers costs;

    State(Device& d,const render::Plan& plan,std::string_view prefix,CastView actors,uint32_t count,
          const State* prior,MotionProviders providers):device(d){
        ensure(count&&count<=64&&!prefix.empty(),"Invalid character publication parameters");
        ensure(!prior||&prior->device==&d,"Character replacement requires the same device");
        Prepared input(actors,d.props.limits);
        const auto ports=input.bind(plan,prefix,providers);
        world=ports.at("world");
        if(auto at=ports.find("jointWorld");at!=ports.end())palette=at->second;
        if(auto at=ports.find("shapeWeights");at!=ports.end())weights=at->second;
        gpu::StagingBudget budget;
        character_upload::Geometry buffers(d,budget);
        character_upload::Textures images(d,budget);
        const auto queue=d.graphQueue();
        auto reuse=[&](const std::string& key,uint32_t index,const Streams& data){
            assets.emplace(key,ColdPage{fixed.size(),data});
            if(!prior)return false;
            const auto found=prior->assets.find(key);
            if(found==prior->assets.end()||!(found->second.bytes==data))return false;
            // Preserve the resource owner, point, version and generation.
            // Only the numeric port belongs to the new plan.
            fixed.push_back(prior->fixed.at(found->second.slot));
            fixed.back().port=index;
            return true;
        };
        input.streams([&](auto name,const Streams& stream,VkBufferUsageFlags usage){
            auto index=ports.at(name);
            if(reuse(name,index,stream)){
                costs.retainedStaticBytes+=stream.bytes;
                return;
            }
            auto data=buffers.stage(d.buffer(stream.bytes,usage|VK_BUFFER_USAGE_TRANSFER_DST_BIT),stream.bytes,
                [&](Buffer& host){
                    stream.fill(host.mapped);
                    STUDIO_VK(vmaFlushAllocation(host.allocator,host.allocation,0,host.bytes));
                });
            const gpu::Producer producer{queue,{VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT},
                1,data->identity,1};
            fixed.push_back(bufferInput(index,*data,producer,data));
        });
        buffers.flush();
        pages.reserve(count);
        for(uint32_t i=0;i<count;++i){
            auto page=std::make_shared<Animated>();
            page->world=d.buffer(sizeof(SceneData),VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,true);
            if(palette)page->palette=d.buffer(input.paletteBytes(),storage,true);
            if(weights)page->weights=d.buffer(input.weightBytes(),storage,true);
            if(weights&&!input.asset.layout.channels){
                const uint32_t empty{};
                page->weights.write(&empty,sizeof(empty));
            }
            pages.push_back(std::move(page));
        }
        for(auto& [key,t]:input.maps){
            auto& decoded=input.decoded.at(t.index);
            auto live=ports.find(t.name);
            if(live==ports.end())continue;
            const auto index=live->second;
            const auto& desc=plan.description().resources.at(index);
            // The role is part of the name (base/sRGB vs linear data). A
            // matching encoded source has already passed shape validation.
            Streams encoded;
            encoded.add(input.asset.textures[t.index]->bytes);
            if(reuse(t.name,index,encoded)){
                costs.retainedTextureBytes+=decoded.bytes();
                continue;
            }
            if(!decoded.pixels)decoded.decode(*input.asset.textures[t.index]);
            auto asset=character_upload::texture(d,desc.width,desc.height,t.srgb);
            auto im=images.stage(std::move(asset),decoded.bytes(),
                [&](Buffer& host){host.write(decoded.pixels.get(),host.bytes);});
            // The motion bank is fresh even if every mesh buffer survived.
            const gpu::Producer producer{queue,{VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT},
                1,pages.front()->world.identity,uint64_t(index)+1};
            const gpu::SampledImage image{im->handle,im->view,VK_IMAGE_VIEW_TYPE_2D,im->format,im->extent,im->aspect,
                im->layers,uint32_t(im->samples),im->mips};
            fixed.push_back({index,{},producer,im,image,desc.semantic});
        }
        images.flush();
        for(auto& page:fixed)if(!page.producer.ready)page.producer.ready=d.submittedPoint();
        costs.staticBytes=buffers.bytes;
        costs.textureBytes=images.bytes;
        costs.stagingPeak=budget.peakBytes;
        costs.submissions=buffers.submits+images.submits;
        groups=std::move(input.asset.groups);
        imports=std::move(input.asset.imports);
        layout=std::move(input.asset.layout);
        publisher.installed(layout);
    }
    std::optional<CharacterMotion> motion(CastView actors,uint64_t display){
        auto it=std::ranges::find_if(pages,[](auto& page){return page.use_count()==1;});
        if(it==pages.end()){++costs.blocked;return std::nullopt;}
        auto& page=**it;
        CharacterMotion frame;
        uint64_t upload{};
        frame.pose=layout.upload(publisher,actors,page.palette,page.weights,upload,nullptr,display,
                                 palette.has_value(),weights.has_value());
        const auto& receipt=frame.pose;
        if(page.installed!=receipt.flags){
            SceneData controls{};
            controls.flags.x=layout.vertices;
            controls.count.z=receipt.morphs.count;
            controls.count.w=receipt.flags;
            page.world.write(&controls,sizeof(controls));
            page.installed=receipt.flags;
            costs.uniformBytes+=sizeof(controls);
        }
        auto input=[&](uint32_t index,const Buffer& b){
            const gpu::Producer producer{device.graphQueue(),{VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_WRITE_BIT},
                receipt.version.sequence,receipt.version.world,b.identity};
            return bufferInput(index,b,producer,*it);
        };
        frame.rows[frame.count++]=input(world,page.world);
        if(palette)frame.rows[frame.count++]=input(*palette,page.palette);
        if(weights)frame.rows[frame.count++]=input(*weights,page.weights);
        ++costs.frames;
        costs.paletteBytes+=upload-receipt.weightBytes;
        costs.weightBytes+=receipt.weightBytes;
        return frame;
    }
};
CharacterSource::CharacterSource(Device& d,const render::Plan& p,std::string_view name,CastView actors,uint32_t slots,
                                 const CharacterSource* previous,MotionProviders providers):
    state_(std::make_unique<State>(d,p,name,actors,slots,previous?previous->state_.get():nullptr,providers)){}
bool CharacterSource::needsAnimation()const{return state_->palette||state_->weights;}
CharacterSource::~CharacterSource()=default;
std::span<const Input> CharacterSource::fixed()const{return state_->fixed;}
std::optional<CharacterMotion> CharacterSource::motion(CastView actors,uint64_t display){
    return state_->motion(actors,display);
}
std::optional<CharacterPage> CharacterSource::sample(CastView actors,uint64_t display){
    auto fresh=motion(actors,display);
    if(!fresh)return {};
    CharacterPage page{fresh->pose};
    page.inputs.reserve(fixed().size()+fresh->inputs().size());
    page.inputs.insert(page.inputs.end(),fixed().begin(),fixed().end());
    for(auto& input:fresh->inputs())page.inputs.push_back(std::move(input));
    return page;
}
CharacterTransfers CharacterSource::costs()const{return state_->costs;}
} // namespace studio::bridge
