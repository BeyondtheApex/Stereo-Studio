#pragma once
#include "CharacterCast.hpp"
#include "character/PressureProbe.hpp"
#include "runtime/animation/Publication.hpp"
#include "contracts/generated/Gpu.hpp"
#include "gpu/Device.hpp"
#include <array>
#include <algorithm>
#include <cstring>
#include <limits>

namespace studio {
struct SkinDraw {
    uint32_t material{},first{},count{};
    int32_t vertexBase{};
};
struct SkinLayout : animation::Layout {
    std::vector<SkinDraw> draws;
    uint32_t vertices{},groups{};

    // Mapped storage is already the consumer's allocation. There is no
    // intermediate packed vector, transfer buffer or separate submission.
    animation::Receipt upload(animation::Publisher& source,CastView actors,Buffer& palette,Buffer& weights,
                             uint64_t& bytes,const PressurePacket* pressure,uint64_t displayVersion,bool needPalette=true,
                             bool needWeights=true){
        static_assert(std::is_same_v<glm::mat4,decltype(contract::gpu::SceneData::lightVP)>);
        return source.publish(*this,actors,displayVersion,[&](const animation::Sample& pose,const auto& writeSleeves){
            if(pressure&&!needWeights)throw std::invalid_argument("Pressure needs owned shape weights");
            const uint32_t head=needWeights?(pose.sleeves?channels:morphs):0;
            const size_t weightBytes=size_t(head)*sizeof(float)+(pressure?sizeof(*pressure):0);
            const auto destination=[](Buffer& buffer,size_t length)->std::span<std::byte>{
                if(!length)return {};
                if(!buffer.handle||!buffer.identity||!buffer.mapped||length>buffer.bytes||
                   !(buffer.usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))
                    throw std::invalid_argument("Missing mapped skin storage");
                return {static_cast<std::byte*>(buffer.mapped),length};
            };
            // A complete GPU producer can omit the animated base palette.
            // Expressions, sleeve controls and pressure remain independent.
            auto matrices=destination(palette,needPalette?pose.palette.layout().bytes():0);
            auto values=destination(weights,weightBytes);
            if((needPalette&&(matrices.empty()||matrices.size()!=palette.bytes))||
               (weightBytes&&weights.identity==palette.identity)|| (pressure&&head>=0x01000000u))
                throw std::invalid_argument("Inconsistent skin storage");
            const auto version=pose.palette.version;
            if(needPalette)pose.palette.write(matrices,version);
            auto* floats=reinterpret_cast<float*>(values.data());
            if(needWeights){
                pose.morphs.write(values,version);
                if(pose.sleeves)writeSleeves(std::span(floats+morphs,channels-morphs));
            }
            // GPU and table owners supply every lane, including sleeve
            // controls. Their values cannot be inferred from the CPU pose.
            uint32_t flags=(poses.size()>1?2u:0u)|((needWeights?pose.sleeves:sleeves)?1u:0u);
            if(pressure){
                std::memcpy(floats+head,pressure,sizeof(*pressure));
                flags|=4u|(head<<8);
            }
            if(needPalette)STUDIO_VK(vmaFlushAllocation(palette.allocator,palette.allocation,0,matrices.size()));
            if(weightBytes)STUDIO_VK(vmaFlushAllocation(weights.allocator,weights.allocation,0,weightBytes));
            bytes+=matrices.size()+weightBytes;
            return animation::Receipt{version,pose.palette.layout(),pose.morphs.layout(),pose.displayVersion,
                                      weightBytes,flags,needPalette?palette.identity:0,needWeights?weights.identity:0};
        });
    }
};

// One cold record describes the bytes backing the currently installed skin
// buffers. The imports own every non-zero span. No actor, pose or mutable
// animation data survives a scene change through this record.
struct SkinStreams {
    std::vector<Character::Imported> imports;
    std::vector<uint32_t> mask;
    struct Ranges {
        struct Span {const void* ptr;size_t bytes;};
        std::vector<Span> parts;
        size_t bytes{};
        template<class T> void add(const std::vector<T>& v){
            if(!v.empty()){
                size_t n=v.size()*sizeof(T);parts.push_back({v.data(),n});bytes+=n;
            }
        }
        void zero(size_t n){parts.push_back({nullptr,n});bytes+=n;}
        bool operator==(const Ranges& other)const{
            return bytes==other.bytes&&std::ranges::equal(parts,other.parts,[](Span a,Span b){
                if(a.bytes!=b.bytes)return false;
                if(a.ptr==b.ptr)return true;
                return a.ptr&&b.ptr&&!std::memcmp(a.ptr,b.ptr,a.bytes);
            });
        }
        void fill(void* destination)const{
            auto* out=static_cast<std::byte*>(destination);
            for(auto part:parts){
                if(part.ptr)std::memcpy(out,part.ptr,part.bytes);
                else std::memset(out,0,part.bytes);
                out+=part.bytes;
            }
        }
    };
    struct Group {
        glm::uvec4 vertices,offsets;
        bool operator==(const Group&) const=default;
    };
    static_assert(sizeof(Group)==32);
    std::vector<Group> groups;
    Ranges rest,indices,shapes,deltas,corrections;
};

// Only the immutable source ranges move into the installed record.
struct SkinUpload final : SkinStreams {
    struct Source {uint32_t vertex{},index{},material{},delta{},extra{};};
    std::vector<const CharacterTexture*> textures;
    std::vector<CharacterMaterial> materials;
    SkinLayout layout;

    void plan(CastView actors,const VkPhysicalDeviceLimits& limits){
        ensure(!actors.empty(),"Empty cast");
        layout.reserve(actors.size());
        std::vector<Source> sources(actors.size());
        for(size_t i=0;i<actors.size();++i){
            auto member=actors[i];
            ensure(member.character&&member.source<=i&&actors[member.source].source==member.source,"Invalid mesh alias");
            const Character& a=*member.character;
            const auto& first=*actors[member.source].character;
            const auto n=a.vertices().size();
            const auto joints=a.skinMatrices().size();
            const auto morphs=a.morphDeltas().empty()?0:a.morphWeights().size();
            ensure(n&&joints&&!a.indices().empty(),"Empty character");
            ensure(i==member.source||a.sharesAsset(first),"Cast has mismatched static geometry");
            ensure(first.vertices().size()==n&&first.skinMatrices().size()==joints&&first.morphWeights().size()==a.morphWeights().size()
                    &&first.skinOverrides().size()==a.skinOverrides().size(),"Incompatible instances");
            ensure(n+layout.vertices<=limits.maxStorageBufferRange/sizeof(contract::gpu::SurfaceVertex)
                &&joints+layout.joints<=limits.maxStorageBufferRange/sizeof(glm::mat4)
                &&morphs+layout.morphs+actors.size()*2<=limits.maxStorageBufferRange/sizeof(float),"Animated cast exceeds storage buffer limit");
            auto& s=sources[member.source];
            if(i==member.source){
                imports.push_back(a.imported());
                s={uint32_t(rest.bytes/sizeof(CharacterVertex)),uint32_t(indices.bytes/4),uint32_t(materials.size()),
                   uint32_t(deltas.bytes/sizeof(CharacterDelta)),uint32_t(corrections.bytes/sizeof(CharacterSkinOverride))};
                rest.add(a.vertices());indices.add(a.indices());corrections.add(a.skinOverrides());
                if(morphs){
                    ensure(a.morphRanges().size()==n,"Morph range count does not match vertices");
                    for(auto row:a.morphRanges())ensure(size_t(row.x)+row.y<=a.morphDeltas().size(),"Morph range outside sparse data");
                    for(const auto& d:a.morphDeltas())
                        ensure(d.position.w>=0&&d.position.w<float(morphs)&&std::floor(d.position.w)==d.position.w,"Invalid morph weight index");
                    shapes.add(a.morphRanges());deltas.add(a.morphDeltas());
                }else shapes.zero(n*sizeof(glm::uvec2));
                for(auto m:a.materials()){
                    for(auto* t:{&m.baseColorTexture,&m.normalTexture,&m.metallicRoughnessTexture})if(*t>=0){
                        ensure(size_t(*t)<a.textures().size(),"Invalid material texture");
                        *t+=int(textures.size());
                    }
                    materials.push_back(std::move(m));
                }
                for(const auto& texture:a.textures())textures.push_back(&texture);
                ensure(rest.bytes<=limits.maxStorageBufferRange&&deltas.bytes<=limits.maxStorageBufferRange&&
                       corrections.bytes<=limits.maxStorageBufferRange&&indices.bytes/4<=UINT32_MAX,"Static cast exceeds device limits");
                for(const auto& v:a.vertices())if(v.uv.w!=0){
                    const float x=std::abs(v.uv.w);
                    ensure(x>=1&&x<=float(a.skinOverrides().size())&&std::floor(x)==x,"Invalid alternate skin index");
                }
                for(const auto& v:a.skinOverrides())
                    for(int k=0;k<4;++k)if(v.weights[k]>0)ensure(v.joints[k]<joints,"Invalid alternate joint");
            }
            for(const auto& primitive:a.primitives()){
                ensure(primitive.material<a.materials().size()&&size_t(primitive.firstIndex)+primitive.indexCount<=a.indices().size(),
                       "Invalid character primitive");
                layout.draws.push_back({1+s.material+primitive.material,s.index+primitive.firstIndex,primitive.indexCount,int32_t(layout.vertices)});
            }
            layout.poses.push_back({layout.joints,layout.morphs,uint32_t(joints),uint32_t(morphs),member.source,a.vertices().data()});
            if(actors.size()>1)for(uint32_t j=0;j<n;j+=128)
                groups.push_back({{s.vertex+j,layout.vertices+j,std::min(128u,uint32_t(n)-j),uint32_t(i)},
                                  {layout.joints,layout.morphs,s.delta,s.extra}});
            layout.groups+=(uint32_t(n)+127)/128;
            layout.vertices+=uint32_t(n);layout.joints+=uint32_t(joints);layout.morphs+=uint32_t(morphs);
        }
        layout.sleeves=corrections.bytes>0;
        layout.channels=layout.morphs+(layout.sleeves?uint32_t(actors.size())*2u:0u);
        ensure(layout.groups<=limits.maxComputeWorkGroupCount[0]&&groups.size()*sizeof(Group)<=limits.maxStorageBufferRange,
               "Cast exceeds compute grid");
    }
};
} // namespace studio
