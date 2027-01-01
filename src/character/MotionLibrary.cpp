#include "MotionLibrary.hpp"

#include <cctype>
#include <mutex>
#include <numbers>

namespace studio::rig {
namespace {
namespace fs=std::filesystem;
using Names=std::unordered_map<std::string,int>;

std::shared_ptr<const MotionSet> load(const fs::path& file) {
    static std::mutex lock;
    static std::unordered_map<fs::path,std::weak_ptr<const MotionSet>> cache;
    const auto path=fs::absolute(file).lexically_normal();
    auto cached=[&]()->std::shared_ptr<const MotionSet> {
        auto found=cache.find(path);
        return found==cache.end()?nullptr:found->second.lock();
    };
    // Never hold the global cache mutex during file access or decoding.
    std::shared_ptr<const MotionSet> prior;
    {
        std::lock_guard guard(lock);
        prior=cached();
    }
    if(prior&&prior->inputs.matches())return prior;
    auto asset=importMotionSet(path);
    check(asset->inputs.unchanged(),"motion file changed while importing");
    std::lock_guard guard(lock);
    if(auto shared=cached();shared&&shared->inputs==asset->inputs)return shared;
    std::erase_if(cache,[](const auto& entry){return entry.second.expired();});
    cache[path]=asset;
    return asset;
}

std::string semantic(std::string_view label) {
    // Namespace prefixes are common when clips and rigs use separate exports.
    if(auto sep=label.find_last_of(":|");sep!=label.npos)label.remove_prefix(sep+1);
    std::string out;
    for(unsigned char c:label)if(std::isalnum(c))out+=char(std::tolower(c));
    if(out.starts_with("mixamorig"))out.erase(0,9);
    if(out=="pelvis"||out=="hip")return "hips";
    std::string side;
    if(out.starts_with("left")){side="left";out.erase(0,4);}
    else if(out.starts_with("right")){side="right";out.erase(0,5);}
    else if(out.size()>1&&(out.back()=='l'||out.back()=='r')&&label.size()>=2&&
            std::string_view("._- ").find(label[label.size()-2])!=label.npos) {
        side=out.back()=='l'?"left":"right";
        out.pop_back();
    }
    if(side.empty())return out;
    if(out=="thigh"||out=="upperleg")out="upleg";
    else if(out=="shin"||out=="calf"||out=="lowerleg")out="leg";
    else if(out=="ankle")out="foot";
    else if(out=="toe"||out=="toes")out="toebase";
    else if(out=="clavicle"||out=="collar")out="shoulder";
    else if(out=="upperarm"||out=="humerus")out="arm";
    else if(out=="lowerarm"||out=="elbow")out="forearm";
    else if(out=="wrist")out="hand";
    return side+out;
}
Names indexNames(const std::vector<Node>& nodes,bool aliases) {
    Names result;
    for(size_t i=0;i<nodes.size();++i) {
        auto name=aliases?semantic(nodes[i].name):nodes[i].name;
        if(!name.empty()&&!result.emplace(name,int(i)).second)result[name]=none;
    }
    return result;
}
int requireName(const Names& names,const std::string& name,std::string_view group) {
    auto it=names.find(name);
    if(it==names.end()||it->second==none)
        error("missing or ambiguous "+std::string(group)+" '"+name+"'. Check studio_inspect --motions and the target rig.");
    return it->second;
}
std::vector<int> correspond(const SourceSettings& spec,const std::vector<Node>& src,const std::vector<Node>& dst) {
    std::vector<int> map(src.size(),none),back(dst.size(),none);
    const auto in=indexNames(src,false),out=indexNames(dst,false);
    for(const auto& [from,to]:spec.joints) {
        int a=requireName(in,from,"source joint");
        int b=requireName(out,to,"target joint");
        check(map[a]==none&&back[b]==none,"duplicate source or destination joint mapping");
        map[a]=b;back[b]=a;
    }
    // Explicit entries win, then exact names, finally unique semantic aliases.
    for(bool aliases:{false,true}) {
        const auto l=aliases?indexNames(src,true):in;
        const auto r=aliases?indexNames(dst,true):out;
        for(const auto& [name,a]:l)if(a!=none&&map[a]==none) {
            auto it=r.find(name);
            if(it==r.end()||it->second==none||back[it->second]!=none)continue;
            map[a]=it->second;back[it->second]=a;
        }
    }
    return map;
}
quat basis(const mat3& axes) {
    check(glm::determinant(axes)>0,"motion retarget requires nonsingular, right-handed bind transforms");
    const auto up=unit(axes[1],Y);
    const auto z=unit(glm::cross(axes[0],up),Z);
    return glm::normalize(glm::quat_cast(mat3(glm::cross(up,z),up,z)));
}
mat3 parentBasis(const std::vector<Node>& nodes,int id,mat3 facing) {
    int parent=nodes[id].parent;
    return parent==none?facing:facing*mat3(nodes[parent].bind);
}
quat rotation(vec4 xyzw) {
    const float norm=glm::length(xyzw);
    check(norm>1.e-6f&&finite(norm),"invalid motion quaternion");
    return quat(xyzw.w,xyzw.x,xyzw.y,xyzw.z)/norm;
}
vec3 translate(const Map& m,vec3 x) {
    return m.rest.pos+m.translation*(x-m.source.pos);
}
quat orient(const Map& m,quat q) {
    return glm::normalize(m.pre*q*m.post);
}
float sampleTime(const BoundClip& c,float t,bool loop) {
    if(!loop||c.duration==0)return std::clamp(t,0.f,c.duration);
    auto x=std::fmod(t,c.duration);
    return x<0?x+c.duration:x;
}
} // namespace

std::shared_ptr<const MotionSource> mapMotion(const Destination& dest,const SourceSettings& spec) {
    auto result=std::make_shared<MotionSource>();
    auto& s=*result;
    s.id=spec.id;s.data=load(spec.file);s.ozz=spec.ozz;
    const auto& src=s.data->nodes;
    const auto& dst=dest.nodes;
    const auto map=correspond(spec,src,dst);
    std::vector<int> back(dst.size(),none);
    for(size_t i=0;i<map.size();++i)if(map[i]!=none)back[map[i]]=int(i);
    auto mapped=[&](int target){return target==none?none:back[target];};
    if(!spec.root.empty()) {
        s.root=requireName(indexNames(src,false),spec.root,"source root");
        check(map[s.root]!=none,"source root needs a matching target joint or explicit mapping");
    } else s.root=mapped(dest.pelvis);
    if(spec.yaw)s.yaw=*spec.yaw;
    else {
        int r=mapped(dest.arms[0].upper),l=mapped(dest.arms[1].upper);
        if(r==none||l==none){r=mapped(dest.legs[0].hip);l=mapped(dest.legs[1].hip);}
        if(r!=none&&l!=none) {
            const vec3 across=position(src[l].bind)-position(src[r].bind);
            s.yaw=std::atan2(across.z,across.x);
        }
    }
    float targetLength=0.f,sourceLength=0.f;
    for(const auto& leg:dest.legs) {
        int a=mapped(leg.hip),b=mapped(leg.knee),c=mapped(leg.ankle);
        if(a==none||b==none||c==none)continue;
        auto length=[](const auto& nodes,int i,int j,int k) {
            return glm::distance(position(nodes[i].bind),position(nodes[j].bind))+
                   glm::distance(position(nodes[j].bind),position(nodes[k].bind));
        };
        targetLength+=length(dst,leg.hip,leg.knee,leg.ankle);
        sourceLength+=length(src,a,b,c);
    }
    s.scale=spec.scale.value_or(sourceLength>tolerance?targetLength/sourceLength:1.f);
    check(s.scale>0&&finite(s.scale),"invalid leg-length ratio in motion source");
    const auto sourceFrame=glm::mat3_cast(glm::angleAxis(s.yaw,Y));
    const auto targetFrame=glm::mat3_cast(glm::angleAxis(dest.facing,Y));
    s.joints.resize(src.size());
    for(size_t i=0;i<src.size();++i) {
        const int j=map[i];
        if(j==none)continue;
        auto& m=s.joints[i];
        m.target=j;m.source=src[i].rest;m.rest=dst[j].rest;
        const auto sourceBind=basis(sourceFrame*mat3(src[i].bind));
        const auto targetBind=basis(targetFrame*mat3(dst[j].bind));
        const auto change=glm::conjugate(targetBind)*sourceBind;
        // Conjugate the source's local delta by the bind-frame change. Merely
        // copying local quaternions breaks rigs with differing bone roll.
        m.pre=glm::normalize(m.rest.rot*change*glm::conjugate(m.source.rot));
        m.post=glm::conjugate(change);
        const auto from=parentBasis(src,int(i),sourceFrame);
        const auto to=parentBasis(dst,j,targetFrame);
        m.translation=glm::inverse(to)*from*s.scale;
        m.translate=spec.translation==SourceSettings::Translation::All||
                    (int(i)==s.root&&spec.translation==SourceSettings::Translation::Root);
        if(int(i)==s.root) {
            s.parent=to;s.inverseParent=glm::inverse(to);s.parentRotation=basis(to);
        }
    }
    return result;
}

void bindLayer(Layer& layer,const std::shared_ptr<const MotionSource>& source,const std::vector<Node>& dst) {
    auto result=std::make_shared<BoundClip>();
    auto& bound=*result;
    bound.source=source;
    const auto& motion=source->data->motions[layer.clip];
    bound.start=motion.start;
    bound.duration=source->data->clips[layer.clip].duration;
    bound.coverage.resize(dst.size(),vec4(0));
    std::vector<bool> enabled(dst.size());
    for(int j:layer.mask)enabled[j]=true;
    for(const auto& track:motion.tracks) {
        const auto& m=source->joints[track.node];
        if(m.target==none||!enabled[m.target]||(track.kind==Property::Position&&!m.translate))continue;
        const int property=int(track.kind);
        auto& active=bound.coverage[m.target];
        check(property<3&&active[property]==0,"duplicate transform channel in imported clip");
        active[property]=1;
        bound.channels.push_back({&track,&m});
        if(track.node==source->root) {
            if(track.kind==Property::Position)bound.rootTranslation=&track;
            if(track.kind==Property::Rotation)bound.rootRotation=&track;
        }
    }
    std::erase_if(layer.mask,[&](int j){return bound.coverage[j]==vec4(0);});
    check(!layer.mask.empty(),"source clip has no animated channels in the target mask. Inspect source joints or add explicit joint mappings.");
    if(layer.rootMode!=RootMode::Bone) {
        check(bound.duration>=.001f,"root motion requires a positive clip duration");
        check(bound.rootTranslation||bound.rootRotation,"missing animated root in the mapped clip or mask");
        check(layer.rootMode!=RootMode::Extract||!layer.additive,"root extraction requires an override layer");
    }
    layer.imported=std::move(result);
}

namespace {
float twist(const MotionSource& s,const Map& m,quat value) {
    const auto delta=s.parentRotation*value*glm::conjugate(m.rest.rot)*glm::conjugate(s.parentRotation);
    if(std::abs(delta.y)+std::abs(delta.w)<tolerance)return 0;
    return std::remainder(2*std::atan2(delta.y,delta.w),2*std::numbers::pi_v<float>);
}
void strip(const MotionSource& s,Transform& out) {
    const auto& m=s.joints[s.root];
    const auto d=s.parent*(out.pos-m.rest.pos);
    out.pos=m.rest.pos+s.inverseParent*(Y*d.y);
    const auto yaw=twist(s,m,out.rot);
    out.rot=glm::normalize(glm::angleAxis(-yaw,glm::conjugate(s.parentRotation)*Y)*out.rot);
}
} // namespace

Binding::Binding(std::shared_ptr<const Program> channels,std::shared_ptr<const int> actor)
    :program(std::move(channels)),identity(std::move(actor)){
    for(size_t i=0;i<program->layers.size();++i){
        const auto& layer=program->layers[i];
        if(!layer.imported||!layer.imported->source->ozz)continue;
#if defined(STUDIO_CHARACTER_OZZ)
        if(cursors.empty())cursors.resize(program->layers.size());
        cursors[i]=makeOzz(layer.imported->source->data,layer.clip);
#else
        error("ozz sampler disabled. Configure STUDIO_CHARACTER_OZZ_ROOT or choose sampler 'native'.");
#endif
    }
}

void sampleLayer(const Layer& layer,const ClipSampler* sampler,float t,const std::vector<Node>& nodes,std::vector<Transform>& output) {
    auto& bound=*layer.imported;
    const float phase=sampleTime(bound,t,layer.loop);
    const float at=bound.start+phase;
    const auto* fast=sampler?sampler->sample(bound.duration>0?phase/bound.duration:0):nullptr;
    for(int j:layer.mask)output[j]=nodes[j].rest;
    for(const auto& channel:bound.channels) {
        const auto& track=*channel.track;
        const auto& m=*channel.mapping;
        auto& out=output[m.target];
        // Preserve exact STEP and Hermite interpolation, as well as root travel
        // even when the optional linear-channel sampler is enabled.
        const auto* baked=fast&&track.curve==Curve::Linear&&track.node!=bound.source->root?fast+track.node:nullptr;
        switch(track.kind) {
        case Property::Position:
            out.pos=translate(m,baked?baked->pos:vec3(track.sample(at)));break;
        case Property::Rotation:
            out.rot=orient(m,baked?baked->rot:rotation(track.sample(at)));break;
        case Property::Scale: {
            const auto scale=baked?baked->scale:vec3(track.sample(at));
            out.scale=m.rest.scale*(scale/m.source.scale);
            break;
        }
        default:break;
        }
    }
    if(layer.rootMode!=RootMode::Bone) {
        const auto& s=*bound.source;
        strip(s,output[s.joints[s.root].target]);
    }
}

namespace {
// Planar rigid transforms. The cycle displacement rotates with the character,
// so repeated turn-and-step clips trace an arc rather than translating along
// the initial heading forever. Double precision keeps long takes stable.
struct Travel {
    glm::dvec3 p{};
    double yaw{};
};
Travel compose(const Travel& a,const Travel& b) {
    return {a.p+glm::angleAxis(a.yaw,glm::dvec3(Y))*b.p,a.yaw+b.yaw};
}
Travel inverse(const Travel& v) {
    return {glm::angleAxis(-v.yaw,glm::dvec3(Y))*(-v.p),-v.yaw};
}
Travel power(Travel base,int64_t n) {
    if(n<0) {base=inverse(base);n=-n;}
    Travel total;
    for(;n>0;n>>=1) {
        if(n&1)total=compose(total,base);
        base=compose(base,base);
    }
    return total;
}
Travel rootAt(const BoundClip& c,float t) {
    const auto& s=*c.source;
    const auto& map=s.joints[s.root];
    Travel out;
    if(c.rootTranslation) {
        auto p=vec3(c.rootTranslation->sample(t+c.start));
        out.p=s.parent*(map.translation*(p-map.source.pos));
        out.p.y=0;
    }
    if(c.rootRotation) {
        const auto q=rotation(c.rootRotation->sample(t+c.start));
        out.yaw=twist(s,map,orient(map,q));
    }
    return out;
}
Travel rootDelta(const Layer& layer,float begin,float end) {
    const auto& c=*layer.imported;
    float start=layer.offset+(begin-layer.start)*layer.speed;
    float stop=layer.offset+(end-layer.start)*layer.speed;
    const auto a=rootAt(c,sampleTime(c,start,layer.loop));
    const auto b=rootAt(c,sampleTime(c,stop,layer.loop));
    Travel result=compose(inverse(a),b);
    if(layer.loop) {
        auto loops=int64_t(std::floor(double(stop)/c.duration))-int64_t(std::floor(double(start)/c.duration));
        if(loops!=0) {
            const auto cycle=compose(rootAt(c,c.duration),inverse(rootAt(c,0)));
            result=compose(compose(inverse(a),power(cycle,loops)),b);
        }
    }
    result.yaw=std::remainder(result.yaw,2*std::numbers::pi);
    return result;
}
Travel increment(const Program& program,float begin,float end) {
    const auto middle=.5f*(begin+end);
    Travel total;
    double weights=0;
    for(const auto& layer:program.layers) {
        // Integration intervals split exactly at every layer boundary.
        // Test overlap before sampling. A midpoint one float apart from
        // the end can round to it. Pose inclusion must not drop travel.
        if(layer.rootMode!=RootMode::Extract||begin>=layer.end||end<=layer.start)continue;
        const double w=layerEnvelope(layer,middle);
        if(w<=0)continue;
        const auto delta=rootDelta(layer,begin,end);
        total.p+=w*delta.p;total.yaw+=w*delta.yaw;weights+=w;
    }
    return weights>1?Travel{total.p/weights,total.yaw/weights}:total;
}
} // namespace

void extractRootMotion(Program& program) {
    // Integrate blended velocities on a fixed native clock during compilation.
    // Include every layer/fade boundary, and evaluate the fractional final
    // interval from the actual curves at playback (important for STEP keys).
    std::vector<float> boundaries;
    for(const auto& layer:program.layers)if(layer.rootMode==RootMode::Extract) {
        boundaries.insert(boundaries.end(),{layer.start,layer.start+layer.fadeIn,layer.end-layer.fadeOut,layer.end});
    }
    if(boundaries.empty())return;
    check(program.locomotion.root.empty(),"choose an extracted root or a locomotion root track, not both");
    std::sort(boundaries.begin(),boundaries.end());
    boundaries.erase(std::unique(boundaries.begin(),boundaries.end()),boundaries.end());
    Travel sum;
    program.extracted.push_back({boundaries.front()});
    for(size_t i=1;i<boundaries.size();++i) {
        const float begin=boundaries[i-1],end=boundaries[i];
        const bool active=std::any_of(program.layers.begin(),program.layers.end(),[&](const Layer& layer){
            return layer.rootMode==RootMode::Extract&&layer.start<end&&layer.end>begin;
        });
        const int n=active?std::max(1,int(std::ceil((end-begin)*120))):1;
        float a=begin;
        for(int k=1;k<=n;++k) {
            const float b=k==n?end:begin+(end-begin)*(float(k)/n);
            if(b<=a)continue;
            if(active)sum=compose(sum,increment(program,a,b));
            check(finite(vec3(sum.p))&&finite(float(sum.yaw)),"root trajectory overflow");
            program.extracted.push_back({b,vec3(sum.p),{},float(sum.yaw)});
            a=b;
        }
    }
}
void applyRootMotion(const Program& program,CharacterPose& pose,float nativeHeight) {
    const auto& keys=program.extracted;
    if(keys.empty()||pose.time<=keys.front().t)return;
    auto next=std::upper_bound(keys.begin(),keys.end(),pose.time,[](float t,const auto& key){return t<key.t;});
    auto& previous=*(next-1);
    Travel value{previous.position,previous.yaw};
    if(next!=keys.end()&&previous.t<pose.time)value=compose(value,increment(program,previous.t,pose.time));
    pose.feet+=glm::angleAxis(pose.yaw,Y)*(vec3(value.p)*(pose.height/nativeHeight));
    pose.yaw+=float(value.yaw);
}
} // namespace studio::rig
