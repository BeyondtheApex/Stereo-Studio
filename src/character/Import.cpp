#include "Internal.hpp"
#include "vendor/cgltf.h"

#include <cstring>
#include <numeric>

namespace studio {
using namespace rig;
namespace {
using Bytes = std::vector<uint8_t>;
constexpr size_t maxBytes=512u*1024u*1024u;
constexpr size_t maxVertices=4'000'000;
constexpr size_t maxIndices=16'000'000;

Bytes uriBytes(const char* uri,const std::filesystem::path& dir,size_t limit,assets::Inputs& inputs) {
    check(uri&&*uri,"missing resource URI");
    std::string_view raw(uri);
    if(raw.starts_with("data:")) {
        auto comma=raw.find(',');
        check(comma!=raw.npos&&raw.substr(0,comma).ends_with(";base64"),"expected a base64 data URI");
        raw=raw.substr(comma+1);
        check(raw.size()%4==0&&raw.size()/4*3<=limit+2,"incorrect base64 length");
        const std::string_view symbols="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        unsigned bits=0, count=0;
        Bytes bytes;
        bytes.reserve(raw.size()/4*3);
        size_t eq=raw.find('=');
        if(eq!=raw.npos) {
            check(raw.substr(eq)=="="||raw.substr(eq)=="==","invalid base64 padding");
            raw=raw.substr(0,eq);
        }
        for(char c:raw) {
            size_t at=symbols.find(c);
            check(at!=symbols.npos,"invalid character in base64 data URI");
            bits=(bits<<6)|unsigned(at); count+=6;
            if(count>=8) {
                count-=8;
                bytes.push_back(static_cast<uint8_t>((bits>>count)&255u));
            }
        }
        check(!bytes.empty()&&bytes.size()<=limit,"data URI exceeds local resource limit");
        return bytes;
    }
    std::string filename(raw);
    const size_t decoded=cgltf_decode_uri(filename.data());
    filename.resize(decoded);
    check(filename.find('\0')==filename.npos&&filename.find(':')==filename.npos,"remote or invalid URI");
    const auto local=std::filesystem::path(std::u8string(filename.begin(),filename.end()));
    check(!local.has_root_path() && !local.empty(),"absolute asset path not permitted");
    std::error_code ec;
    auto resolved=std::filesystem::weakly_canonical(dir/local,ec);
    auto relative=resolved.lexically_relative(dir);
    check(!ec&&!relative.empty()&&*relative.begin()!="..","resource outside asset directory");
    return inputs.read(resolved,limit,dir/local);
}
int idx(const cgltf_data& g,const cgltf_node* n) {
    return n?static_cast<int>(n-g.nodes):none;
}
void checkStorage(const cgltf_data& gltf) {
    for(size_t i=0;i<gltf.buffer_views_count;++i) {
        const auto& v=gltf.buffer_views[i];
        check(v.buffer&&!v.has_meshopt_compression,"unsupported compressed or missing buffer view");
        check(v.offset<=v.buffer->size&&v.size<=v.buffer->size-v.offset,"buffer view outside declared range");
    }
    for(size_t i=0;i<gltf.accessors_count;++i) {
        const auto& a=gltf.accessors[i];
        check(a.count>0&&a.count<=maxIndices&&a.stride<=4096&&a.offset<=maxBytes,
              "unsupported accessor bounds");
        if(a.is_sparse) check(a.sparse.count<=a.count&&a.sparse.indices_byte_offset<=maxBytes&&
           a.sparse.values_byte_offset<=maxBytes,"invalid sparse accessor bounds");
    }
}
struct Document {
    std::filesystem::path dir;
    assets::Inputs& inputs;
    Bytes input;
    std::vector<Bytes> external;
    std::unique_ptr<cgltf_data,decltype(&cgltf_free)> file{nullptr,cgltf_free};
    size_t remaining{};
    Document(const std::filesystem::path& source,assets::Inputs& sources,bool motionOnly=false) :
        dir(std::filesystem::weakly_canonical(source).parent_path()),inputs(sources),input(inputs.read(source,maxBytes)) {
        cgltf_options opt{};
        cgltf_data* g=nullptr;
        auto result=cgltf_parse(&opt,input.data(),input.size(),&g);
        if(result!=cgltf_result_success) error("cannot parse glTF / GLB, cgltf result "+std::to_string(int(result)));
        file.reset(g);
        check(g->nodes_count>0&&g->nodes_count<=16384&&(motionOnly||g->skins_count>0)&&g->skins_count<=512,
              "expected a skinned glTF scene with at least one bone");
        check(g->textures_count<=4096&&g->images_count<=4096&&g->materials_count<=4096,"too many resources");
        check(g->animations_count<=4096&&g->buffers_count<=4096,"asset capacity exceeded");
        checkStorage(*g);
        for(size_t i=0;i<g->extensions_required_count;++i) {
            std::string_view ext=g->extensions_required[i];
            if(ext!="KHR_mesh_quantization") error("unsupported required extension "+std::string(ext));
        }
        remaining=maxBytes-input.size();
        external.reserve(g->buffers_count);
        for(size_t i=0;i<g->buffers_count;++i) {
            auto& buf=g->buffers[i];
            if(buf.uri) {
                auto& bytes=external.emplace_back(uriBytes(buf.uri,dir,remaining,inputs));
                check(bytes.size()>=buf.size,"truncated external glTF buffer");
                remaining-=bytes.size();
                buf.data=bytes.data();
            } else {
                check(i==0&&g->bin!=nullptr&&buf.size<=g->bin_size,"truncated GLB binary chunk");
                buf.data=const_cast<void*>(g->bin);
            }
            buf.data_free_method=cgltf_data_free_method_none;
        }
        auto r=cgltf_validate(g);
        if(r!=cgltf_result_success) error("glTF content failed validation, cgltf result "+std::to_string(int(r)));
    }
    CharacterTexture texture(const cgltf_image& image) {
        CharacterTexture t;
        t.name=image.name?image.name:"";
        if(image.buffer_view) {
            auto* data=cgltf_buffer_view_data(image.buffer_view);
            check(data&&image.buffer_view->size<=maxBytes,"invalid embedded texture");
            t.bytes.assign(data,data+image.buffer_view->size);
        } else {
            t.bytes=uriBytes(image.uri,dir,remaining,inputs);
            remaining-=t.bytes.size();
        }
        const auto& b=t.bytes;
        check((b.size()>=8&&std::memcmp(b.data(),"\x89PNG\r\n\x1a\n",8)==0)||
              (b.size()>=3&&b[0]==0xff&&b[1]==0xd8&&b[2]==0xff),"character texture must be PNG or JPEG");
        t.encodedDigest=assets::digest(std::as_bytes(std::span(b)));
        return t;
    }
};
struct Floats {
    std::vector<float> data;
    size_t width{};
    Floats(const cgltf_accessor* a,cgltf_type type,size_t count=0) {
        if(!a) return;
        check(a->type==type&&(!count||a->count==count),"vertex or animation accessor shape mismatch");
        width=cgltf_num_components(a->type);
        check(a->count<=maxBytes/sizeof(float)/width,"oversize accessor");
        data.resize(a->count*width);
        check(cgltf_accessor_unpack_floats(a,data.data(),data.size())==data.size(),"bad numeric accessor");
        for(float f:data) check(std::isfinite(f),"non-finite value in asset");
    }
    explicit operator bool() const {return !data.empty();}
    const float* at(size_t i) const {return &data[i*width];}
};

Transform localTransform(const cgltf_node& n) {
    Transform t;
    if(n.has_matrix) {
        const mat4 m=glm::make_mat4(n.matrix);
        check(finite(m),"non-finite node transform");
        t.pos=position(m);
        mat3 rotation(m);
        for(int i=0;i<3;i++) {
            t.scale[i]=glm::length(rotation[i]);
            check(t.scale[i]>1.e-10f,"singular node matrix");
            rotation[i]/=t.scale[i];
        }
        if(glm::determinant(rotation)<0) {rotation[0]*=-1.f;t.scale.x*=-1.f;}
        check(std::abs(glm::determinant(rotation)-1)<0.001f,"node with shear is not supported");
        t.rot=glm::normalize(glm::quat_cast(rotation));
    } else {
        if(n.has_translation) t.pos=glm::make_vec3(n.translation);
        if(n.has_scale) t.scale=glm::make_vec3(n.scale);
        if(n.has_rotation) {
            const auto& q=n.rotation;
            quat r(q[3],q[0],q[1],q[2]);
            check(glm::length(r)>1.e-8f,"zero node rotation");
            t.rot=glm::normalize(r);
        }
    }
    check(finite(t.matrix()),"non-finite node transform");
    return t;
}

CharacterMaterial material(const cgltf_data& g,const cgltf_material& m) {
    auto tex=[&](const cgltf_texture_view& view) {
        if(!view.texture) return -1;
        check(view.texcoord==0&&!view.has_transform,"material requires unsupported secondary or transformed UVs");
        check(view.texture->image!=nullptr,"missing PNG/JPEG source image");
        return int(view.texture->image-g.images);
    };
    CharacterMaterial out;
    out.name=m.name?m.name:"";
    const auto& p=m.pbr_metallic_roughness;
    out.baseColor=glm::make_vec4(p.base_color_factor);
    out.metallic=p.metallic_factor;
    out.roughness=p.roughness_factor;
    out.doubleSided=m.double_sided!=0;
    out.alphaCutoff=m.alpha_cutoff;
    out.alphaMode=m.alpha_mode==cgltf_alpha_mode_blend?CharacterMaterial::AlphaMode::Blend:
                  m.alpha_mode==cgltf_alpha_mode_mask?CharacterMaterial::AlphaMode::Mask:CharacterMaterial::AlphaMode::Opaque;
    out.baseColorTexture=tex(p.base_color_texture);
    out.normalTexture=tex(m.normal_texture);
    out.normalScale=out.normalTexture==-1?1.0f:m.normal_texture.scale;
    out.metallicRoughnessTexture=tex(p.metallic_roughness_texture);
    check(finite(out.baseColor)&&std::isfinite(out.metallic)&&std::isfinite(out.roughness)&&
          std::isfinite(out.normalScale)&&std::isfinite(out.alphaCutoff),"non-finite material");
    return out;
}

void tangentSpace(std::vector<CharacterVertex>& v,const std::vector<uint32_t>& ix,
                  const CharacterPrimitive& draw,size_t base,bool haveNormal,bool haveTangent) {
    const auto count=v.size()-base;
    std::vector<vec3> t,b;
    if(!haveTangent) {t.resize(count,vec3{});b.resize(count,vec3{});}
    for(size_t i=draw.firstIndex;i<draw.firstIndex+draw.indexCount;i+=3) {
        const auto i0=ix[i],i1=ix[i+1],i2=ix[i+2];
        const vec3 edge1(v[i1].position-v[i0].position),edge2(v[i2].position-v[i0].position);
        if(!haveNormal) {
            auto normal=vec4(glm::cross(edge1,edge2),0);
            for(auto j:{i0,i1,i2}) v[j].normal+=normal;
        }
        if(!haveTangent) {
            const vec2 du(v[i1].uv-v[i0].uv),dv(v[i2].uv-v[i0].uv);
            const auto det=du.x*dv.y-du.y*dv.x;
            if(std::abs(det)<1.e-12f) continue;
            const auto area=glm::length(glm::cross(edge1,edge2));
            const vec3 u=(dv.y*edge1-du.y*edge2)*(area/det);
            const vec3 w=(du.x*edge2-dv.x*edge1)*(area/det);
            for(auto j:{i0,i1,i2}) {t[j-base]+=u;b[j-base]+=w;}
        }
    }
    for(size_t i=base;i<v.size();++i) {
        auto& vert=v[i];
        const auto n=unit(vec3(vert.normal),Y);
        const auto tan=haveTangent?vec3(vert.tangent):t[i-base];
        const auto tangent=unit(tan-n*glm::dot(tan,n),perpendicular(n));
        float sign=haveTangent?vert.tangent.w:glm::dot(glm::cross(n,tangent),b[i-base]);
        vert.normal=vec4(n,0);
        vert.tangent=vec4(tangent,sign<0?-1.f:1.f);
    }
}

void weights(CharacterVertex& v,size_t i,const Floats& joints,const Floats& values,
             const Floats& joints1,const Floats& values1,uint32_t offset,uint32_t jointCount) {
    v.joints=glm::uvec4(offset);
    if(!values) return;
    v.weights=vec4(0);
    float net=0;
    for(bool second:{false,true}) {
        if(second&&!joints1) continue;
        auto* ids=(second?joints1:joints).at(i);
        auto* w=(second?values1:values).at(i);
        for(int k=0;k<4;++k) {
            check(w[k]>=0&&w[k]<=1.001f,"negative or oversize joint weight");
            check(ids[k]>=0&&ids[k]<float(jointCount)&&ids[k]==std::floor(ids[k]),"joint index outside skin");
            net+=w[k];
            if(w[k]<=v.weights.w) continue;
            int at=3;
            while(at>0&&w[k]>v.weights[at-1]) {
                v.weights[at]=v.weights[at-1];
                v.joints[at]=v.joints[at-1];
                --at;
            }
            v.weights[at]=w[k];
            v.joints[at]=offset+uint32_t(ids[k]);
        }
    }
    check(std::abs(net-1.f)<=.025f,"joint weights do not sum to one");
    v.weights/=glm::dot(v.weights,vec4(1));
}

Track makeTrack(const cgltf_data& gltf,const cgltf_animation_channel& channel,const Node& owner) {
    Track track;
    check(channel.target_node&&channel.sampler&&channel.sampler->input&&channel.sampler->output,"incomplete animation channel");
    track.node=idx(gltf,channel.target_node);
    switch(channel.target_path) {
      case cgltf_animation_path_type_weights: track.kind=Property::Weight; break;
      case cgltf_animation_path_type_translation: track.kind=Property::Position; break;
      case cgltf_animation_path_type_rotation: track.kind=Property::Rotation; break;
      case cgltf_animation_path_type_scale: track.kind=Property::Scale; break;
      default: error("unsupported animation channel");
    }
    const auto& s=*channel.sampler;
    track.curve=s.interpolation==cgltf_interpolation_type_step?Curve::Step:
              s.interpolation==cgltf_interpolation_type_cubic_spline?Curve::Hermite:Curve::Linear;
    track.time=Floats(s.input,cgltf_type_scalar).data;
    check(!track.time.empty()&&track.time.front()>=0,"expected nonnegative animation times");
    for(size_t i=1;i<track.time.size();++i)
        check(track.time[i]>track.time[i-1],"animation key times must increase");
    const size_t width=track.curve==Curve::Hermite?3:1;
    const size_t count=track.time.size()*width;
    if(track.kind==Property::Weight) {
        check(owner.shapeCount>0&&count<=12'000'000/owner.shapeCount,"invalid morph curve dimensions");
        auto data=Floats(s.output,cgltf_type_scalar,count*owner.shapeCount);
        track.shape=owner.firstShape;
        track.values.reserve(data.data.size());
        for(float v:data.data)track.values.emplace_back(v,0,0,0);
        return track;
    }
    const bool rotation=track.kind==Property::Rotation;
    auto data=Floats(s.output,rotation?cgltf_type_vec4:cgltf_type_vec3,count);
    track.values.reserve(count);
    for(size_t i=0;i<count;++i) {
        vec4 v=rotation?glm::make_vec4(data.at(i)):vec4(glm::make_vec3(data.at(i)),0);
        if(rotation && i%width==width/2) {
            check(glm::dot(v,v)>tolerance,"degenerate animation rotation");
            v=glm::normalize(v);
        }
        track.values.push_back(v);
    }
    return track;
}
std::vector<bool> readNodes(const cgltf_data& g,std::vector<Node>& nodes,std::vector<int>& order) {
    nodes.resize(g.nodes_count);
    for(size_t i=0;i<g.nodes_count;++i) {
        const auto& n=g.nodes[i];
        nodes[i].parent=idx(g,n.parent);
        nodes[i].name=n.name?n.name:"";
        nodes[i].rest=localTransform(n);
    }
    std::vector<bool> active(g.nodes_count),visited(g.nodes_count);
    const auto* scene=g.scene?g.scene:g.scenes_count?g.scenes:nullptr;
    auto walk=[&](auto&& self,const cgltf_node* n,bool include,int depth)->void {
        check(n&&depth<512,"invalid or excessively deep node hierarchy");
        int i=idx(g,n);
        check(!visited[i],"cycle or shared child in node tree");
        visited[i]=true;
        active[i]=include;
        auto& node=nodes[i];
        node.begin=int(order.size());
        order.push_back(i);
        node.bind=(node.parent==none?mat4(1):nodes[node.parent].bind)*node.rest.matrix();
        check(finite(node.bind),"node transform overflow");
        for(size_t c=0;c<n->children_count;++c) self(self,n->children[c],include,depth+1);
        node.end=int(order.size());
    };
    for(size_t i=0;i<g.nodes_count;++i) if(!g.nodes[i].parent) {
        bool include=!scene;
        if(scene) for(size_t j=0;j<scene->nodes_count;++j) if(scene->nodes[j]==g.nodes+i) include=true;
        walk(walk,g.nodes+i,include,0);
    }
    check(order.size()==g.nodes_count,"invalid cyclic hierarchy");
    return active;
}

void readClips(const cgltf_data& g,const std::vector<Node>& nodes,const std::vector<bool>& active,
               std::vector<CharacterClip>& clips,std::vector<Motion>& motions,bool motionOnly) {
    size_t keys=0;
    for(size_t i=0;i<g.animations_count;++i) {
        const auto& animation=g.animations[i];
        Motion motion;
        motion.start=std::numeric_limits<float>::max();
        float end=0;
        for(size_t j=0;j<animation.channels_count;++j) {
            const auto& channel=animation.channels[j];
            check(channel.target_node,"animation channel missing target");
            if(motionOnly&&channel.target_path==cgltf_animation_path_type_weights)continue;
            const auto& owner=nodes[idx(g,channel.target_node)];
            if(channel.target_path==cgltf_animation_path_type_weights&&!owner.shapeCount&&
                !active[idx(g,channel.target_node)]) continue;
            auto track=makeTrack(g,channel,owner);
            motion.start=std::min(motion.start,track.time.front());
            end=std::max(end,track.time.back());
            keys+=track.values.size();
            check(keys<=12'000'000,"excessive animation data");
            if(track.kind==Property::Weight) {
                // glTF interleaves scalar weights per key (and per tangent).
                // Deinterleave once to share the normal native curve sampler.
                for(size_t k=0;k<owner.shapeCount;++k) {
                    auto& part=motion.tracks.emplace_back();
                    part.node=track.node;
                    part.kind=track.kind;part.curve=track.curve;part.shape=track.shape+k;
                    part.time=track.time;
                    part.values.reserve(track.values.size()/owner.shapeCount);
                    for(size_t index=k;index<track.values.size();index+=owner.shapeCount)
                        part.values.push_back(track.values[index]);
                }
            }else motion.tracks.push_back(std::move(track));
        }
        if(motionOnly&&motion.tracks.empty())continue;
        check(!motion.tracks.empty(),"empty animation");
        clips.push_back({animation.name?animation.name:"Clip "+std::to_string(i),end-motion.start});
        motions.push_back(std::move(motion));
    }
}
} // namespace

std::shared_ptr<const MotionSet> rig::importMotionSet(const std::filesystem::path& source) {
    auto library=std::make_shared<MotionSet>();
    Document document(source,library->inputs,true);
    const auto& g=*document.file;
    auto active=readNodes(g,library->nodes,library->order);
    readClips(g,library->nodes,active,library->clips,library->motions,true);
    check(!library->motions.empty(),"asset contains no skeletal animation");
    return library;
}

void CharacterBuilder::import(const std::filesystem::path& source) {
    Document document(source,inputs);
    const cgltf_data& g=*document.file;
    auto active=readNodes(g,nodes,order);
    for(size_t i=0;i<g.images_count;++i) textures.push_back(document.texture(g.images[i]));
    for(size_t i=0;i<g.materials_count;++i) materials.push_back(material(g,g.materials[i]));
    std::vector<int> offsets(g.skins_count,none);
    bool articulated=false;
    for(size_t ni=0;ni<g.nodes_count;++ni) {
        const auto& node=g.nodes[ni];
        if(!active[ni]||!node.mesh) continue;
        uint32_t offset=uint32_t(slots.size()),jointCount=1;
        if(node.skin) {
            const auto& skin=*node.skin;
            check(skin.joints_count>0&&skin.joints_count<=4096,"unsupported joint count");
            jointCount=uint32_t(skin.joints_count);
            auto& saved=offsets[size_t(node.skin-g.skins)];
            if(saved==none) {
                saved=int(offset);
                Floats inverse(skin.inverse_bind_matrices,cgltf_type_mat4,skin.joints_count);
                for(size_t ji=0;ji<skin.joints_count;++ji) {
                    check(skin.joints[ji],"missing joint node");
                    mat4 matrix=inverse?glm::make_mat4(inverse.at(ji)):mat4(1);
                    check(std::abs(glm::determinant(mat3(matrix)))>1.e-15f,"degenerate inverse bind matrix");
                    slots.push_back({idx(g,skin.joints[ji]),matrix});
                }
            }
            offset=uint32_t(saved);
            articulated=true;
        } else {
            slots.push_back({int(ni),mat4(1)});
        }
        check(slots.size()<=65535,"too many total palette entries");
        auto& owner=nodes[ni];
        owner.firstShape=morphNames.size();
        const auto& mesh=*node.mesh;
        if(mesh.primitives_count) owner.shapeCount=mesh.primitives[0].targets_count;
        check(owner.shapeCount<=512&&owner.firstShape+owner.shapeCount<=4096,"too many morph targets");
        for(size_t target=0;target<owner.shapeCount;++target) {
            float value=node.weights?node.weights[target]:mesh.weights?mesh.weights[target]:0.f;
            check(std::isfinite(value),"invalid morph default");
            auto name=mesh.target_names&&target<mesh.target_names_count?mesh.target_names[target]:nullptr;
            std::string label=name&&*name?name:"target"+std::to_string(target);
            auto duplicate=[&](){return std::find(morphNames.begin(),morphNames.end(),label)!=morphNames.end();};
            if(duplicate()) label=owner.name+"."+label;
            if(duplicate()) label+="#"+std::to_string(morphNames.size());
            check(!duplicate(),"duplicate morph target name");
            morphNames.push_back(label);
            restWeights.push_back(value);
        }
        for(size_t pi=0;pi<node.mesh->primitives_count;++pi) {
            auto& p=node.mesh->primitives[pi];
            check(p.type==cgltf_primitive_type_triangles&&!p.has_draco_mesh_compression,
                  "character geometry must contain uncompressed triangles");
            check(p.targets_count==owner.shapeCount,"inconsistent primitive morph counts");
            auto attr=[&](cgltf_attribute_type kind,int set=0){return cgltf_find_accessor(&p,kind,set);};
            const auto* pos=attr(cgltf_attribute_type_position);
            check(pos&&pos->count>=3&&pos->count<=maxVertices-vertices.size(),"missing or oversized vertex stream");
            const size_t vCount=pos->count;
            const size_t iCount=p.indices?p.indices->count:vCount;
            check(iCount%3==0&&iCount<=maxIndices-indices.size(),"invalid triangle index count");
            const uint32_t materialId=p.material?uint32_t(p.material-g.materials):uint32_t(g.materials_count);
            if(materialId>=materials.size()) materials.emplace_back();
            auto& draw=primitives.emplace_back(CharacterPrimitive{uint32_t(indices.size()),uint32_t(iCount),materialId});
            Floats positions(pos,cgltf_type_vec3);
            Floats normals(attr(cgltf_attribute_type_normal),cgltf_type_vec3,vCount);
            Floats tangents(attr(cgltf_attribute_type_tangent),cgltf_type_vec4,vCount);
            Floats uv(attr(cgltf_attribute_type_texcoord),cgltf_type_vec2,vCount);
            Floats weights0(attr(cgltf_attribute_type_weights),cgltf_type_vec4,vCount);
            Floats joints0(attr(cgltf_attribute_type_joints),cgltf_type_vec4,vCount);
            Floats weights1(attr(cgltf_attribute_type_weights,1),cgltf_type_vec4,vCount);
            Floats joints1(attr(cgltf_attribute_type_joints,1),cgltf_type_vec4,vCount);
            check(bool(joints0)==bool(weights0)&&bool(joints1)==bool(weights1)&&
                  (!node.skin||bool(joints0)),"skin needs JOINTS_0 and WEIGHTS_0");
            check(!attr(cgltf_attribute_type_weights,2),"more than eight weights per vertex");
            const uint32_t base=uint32_t(vertices.size());
            vertices.resize(base+vCount);
            for(size_t i=0;i<vCount;++i) {
                auto& v=vertices[base+i];
                v.position=vec4(glm::make_vec3(positions.at(i)),1);
                v.normal=normals?vec4(glm::make_vec3(normals.at(i)),0):vec4(0);
                if(uv) v.uv=vec4(glm::make_vec2(uv.at(i)),0,0);
                if(tangents) v.tangent=glm::make_vec4(tangents.at(i));
                if(node.skin) weights(v,i,joints0,weights0,joints1,weights1,offset,jointCount);
                else v.joints=glm::uvec4(offset);
            }
            indices.resize(indices.size()+iCount);
            if(p.indices) check(!p.indices->is_sparse,"sparse triangle indices are unsupported");
            for(size_t i=0;i<iCount;++i) {
                const size_t localIndex=p.indices?cgltf_accessor_read_index(p.indices,i):i;
                check(localIndex<vCount,"primitive index outside vertex stream");
                indices[draw.firstIndex+i]=base+uint32_t(localIndex);
            }
            tangentSpace(vertices,indices,draw,base,bool(normals),bool(tangents));
            for(size_t target=0;target<p.targets_count;++target) {
                const auto& shape=p.targets[target];
                const auto lookup=[&](cgltf_attribute_type kind)->const cgltf_accessor* {
                    for(size_t j=0;j<shape.attributes_count;++j)
                        if(shape.attributes[j].type==kind)return shape.attributes[j].data;
                    return nullptr;
                };
                Floats dp(lookup(cgltf_attribute_type_position),cgltf_type_vec3,vCount);
                Floats dn(lookup(cgltf_attribute_type_normal),cgltf_type_vec3,vCount);
                check(dp||dn,"morph requires POSITION or NORMAL attributes");
                for(uint32_t j=0;j<vCount;++j) {
                    vec3 move=dp?glm::make_vec3(dp.at(j)):vec3(0);
                    vec3 turn=dn?glm::make_vec3(dn.at(j)):vec3(0);
                    if(move==vec3(0)&&turn==vec3(0))continue;
                    check(shapeEntries.size()<12'000'000,"too many morph deltas");
                    shapeEntries.push_back({base+j,{vec4(move,float(owner.firstShape+target)),vec4(turn,0)}});
                }
            }
        }
    }
    check(articulated&&!vertices.empty(),"no visible skinned mesh");
    readClips(g,nodes,active,clips,motions,false);
}
} // namespace studio
