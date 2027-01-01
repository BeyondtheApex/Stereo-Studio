#include "Animation.hpp"
#include "MotionLibrary.hpp"
#include "contracts/Vector.hpp"

#include <iostream>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace studio {
using namespace rig;

void Animation::dependencies(assets::WatchList& watched) const {
    if(binding_)for(const auto& layer:binding_->program->layers)
        if(layer.imported)watched.add(layer.imported->source->data->inputs);
}
namespace {
using Json=nlohmann::json;
using Named=std::unordered_map<std::string,int>;

void insert(Named& names,const std::string& key,int index) {
    if(!key.empty()&&!names.emplace(key,index).second) names[key]=none;
}
int named(const Named& table,const std::string& name,std::string_view kind) {
    auto found=table.find(name);
    if(found==table.end()||found->second==none) {
        const auto problem=found==table.end()?"unknown ":"ambiguous ";
        error(problem+std::string(kind)+" '"+name+"'. Inspect the selected avatar with studio_inspect or remap the animation.");
    }
    return found->second;
}
static_assert([]{
    for(size_t i=0;i<std::size(wire::EaseNames);++i)
        if(wire::EaseNames[i]!=wire::JointEaseNames[i])return false;
    return true;
}(),"Scalar and joint ease codes must agree");
float ease(Ease e,float x) {
    switch(e){
    case Ease::Step: return 0;
    case Ease::Cubic:case Ease::Linear: return x;
    case Ease::Smooth: return x*x*(3-2*x);
    case Ease::InQuad: return x*x;
    case Ease::OutQuad: return x*(2-x);
    case Ease::InOutCubic: return x<.5f ? 4*x*x*x: 1-4*(1-x)*(1-x)*(1-x);
    }
    return x;
}
// Slope-limited cubic Hermite interpolation for authored motion. Adjacent
// samples share tangents. A flat interval has zero endpoint tangents, so
// interpolation never departs from an anchor before takeoff or after landing.
float limited(float before,float after,float weight) {
    if(before*after<=0)return 0;
    const float bound=2.25f*std::min(std::abs(before),std::abs(after));
    return std::clamp(glm::mix(before,after,weight),-bound,bound);
}
template<glm::length_t N> glm::vec<N,float> limited(glm::vec<N,float> a,glm::vec<N,float> b,float weight) {
    for(int i=0;i<N;++i)a[i]=limited(a[i],b[i],weight);
    return a;
}
template<class K,class Read>
auto interpolate(const std::vector<K>& keys,const K& a,const K& b,float u,Read read) {
    auto x=read(a),y=read(b);
    using T=decltype(x);
    if(a.ease!=Ease::Cubic||&a==&b)return glm::mix(x,y,u);
    auto slope=[&](const K& key)->T {
        if(&key==&keys.front()||&key==&keys.back())return T(0);
        const auto& prev=*(&key-1);
        const auto& next=*(&key+1);
        const float left=key.t-prev.t,right=next.t-key.t;
        return limited((read(key)-read(prev))/left,(read(next)-read(key))/right,left/(left+right));
    };
    const auto secants=slope(a)*((1-u)*(1-u)*u)-slope(b)*((1-u)*u*u);
    return glm::mix(x,y,u*u*(3-2*u))+secants*(b.t-a.t);
}
template<class K,class Read>
quat interpolateRotation(const std::vector<K>& keys,const K& a,const K& b,float u,Read read) {
    const auto start=read(a);
    if(a.ease!=Ease::Cubic||std::abs(glm::dot(start,read(b)))<.5f)
        return glm::normalize(glm::slerp(start,read(b),u));
    const auto q=interpolate(keys,a,b,u,[&](const K& key){
        auto x=read(key);if(glm::dot(start,x)<0)x=-x;
        return vec4(x.x,x.y,x.z,x.w);
    });
    return glm::normalize(quat(q.w,q.x,q.y,q.z));
}
quat at(const BoneTrack& track,float t) {
    const auto& keys=track.keys;
    if(t<=keys.front().t) return keys.front().value;
    if(t>=keys.back().t) return keys.back().value;
    const auto next=std::upper_bound(keys.begin(),keys.end(),t,[](float seconds,const auto& k){return seconds<k.t;});
    const auto& start=*(next-1);
    const float u=ease(start.ease,(t-start.t)/(next->t-start.t));
    return interpolateRotation(keys,start,*next,u,[](const auto& k){return k.value;});
}
quat readQuaternion(const std::array<float,4>& q) {
    const auto v=vectorOf(q);
    check(finite(v)&&glm::length(v)>1.e-6f&&glm::length(v)<3.e12f,"invalid local rotation");
    return glm::normalize(quat(v.w,v.x,v.y,v.z));
}
float keyTime(double seconds,double duration,float previous){
    check(seconds>=0&&seconds<=duration,"animation key outside duration");
    const float t=float(seconds);
    check(t>previous,"animation keys must increase at float precision");
    return t;
}
void readLocomotion(Locomotion& out,const wire::LocomotionInput& source,double duration) {
    out.referenceHeight=source.referenceHeight;
    out.maxDrop=source.maxDrop;
    out.compensation=source.compensation;
    if(source.root){
        out.root.reserve(source.root->size());
        float prev=-1;
        for(const auto& item:*source.root){
            auto& key=out.root.emplace_back();
            key.t=prev=keyTime(item.t,duration,prev);
            key.ease=item.ease;
            if(item.position)key.position=vectorOf(*item.position);
            if(item.pelvis)key.pelvis=vectorOf(*item.pelvis);
            key.yaw=item.yaw;
        }
    }
    auto feet=[&](const auto& series,auto& keys){
        if(!series)return;
        keys.reserve(series->size());
        float prev=-1;
        for(const auto& item:*series){
            auto& key=keys.emplace_back();
            key.t=prev=keyTime(item.t,duration,prev);
            key.ease=item.ease;
            auto& f=key.target;
            f.position=vectorOf(item.position);
            if(item.rotation)f.rotation=readQuaternion(*item.rotation);
            if(item.knee)f.kneeTarget=vectorOf(*item.knee);
            f.weight=item.weight;
            f.kneeWeight=item.kneeWeight.value_or(item.knee?1.f:0.f);
            f.rotationWeight=item.rotationWeight;
            check(item.knee||f.kneeWeight==0,"a weighted knee needs a pole");
            f.plant=item.plant;
            check(!f.plant||(f.weight==1&&f.rotationWeight==1),"planted foot requires full weight");
            if(keys.size()>1) {
                const auto& previous=keys[keys.size()-2].target;
                if(previous.plant)check(glm::distance(previous.position,f.position)<.0001f&&
                    std::abs(glm::dot(previous.rotation,f.rotation))>.999999f,
                    "plant interval changes anchor; release the foot before its next step");
            }
        }
    };
    feet(source.right,out.feet[0]);
    feet(source.left,out.feet[1]);
    check(out.active(),"locomotion requires at least one track");
}

// Always bracket from absolute time. A planted key owns [t, next.t), so
// arbitrary seeking and reverse playback never depend on a previous update.
template<class Key,class Op>
void bracket(const std::vector<Key>& keys,float t,Op&& op) {
    if(keys.empty())return;
    if(t<=keys.front().t){op(keys.front(),keys.front(),0.f);return;}
    if(t>=keys.back().t){op(keys.back(),keys.back(),0.f);return;}
    auto b=std::upper_bound(keys.begin(),keys.end(),t,[](float x,const Key& k){return x<k.t;});
    const auto& a=*(b-1);
    op(a,*b,ease(a.ease,(t-a.t)/(b->t-a.t)));
}

template<class Input>
void readScalars(const std::vector<Input>& list,const Named& names,
                 std::vector<ScalarTrack>& out,double duration,size_t& total,std::vector<std::string>& missing) {
    constexpr bool digits=std::is_same_v<Input,wire::ScalarInput>;
    std::unordered_set<std::string_view> seen;
    out.reserve(list.size());
    for(const auto& item:list) {
        check(seen.insert(item.target).second,"duplicate expression or digit channel");
        ScalarTrack track;
        track.weight=item.weight;
        track.additive=item.mode==wire::ClipBlendMode::Additive;
        total+=item.keys.size();
        check(total<=65536,"invalid expression key count");
        track.keys.reserve(item.keys.size());
        float prev=-1;
        for(const auto& key:item.keys) {
            auto& k=track.keys.emplace_back();
            k.t=prev=keyTime(key.t,duration,prev);
            if(digits)check(key.value>=(track.additive?-1.f:0.f)&&key.value<=1.f,"digit outside valid range");
            k.value=float(key.value);
            k.ease=Ease(key.ease);
        }
        // Missing channels still consume the key budget and must validate.
        // Ambiguous names, fingers and all required expressions stay strict.
        if constexpr(!digits)if(item.optional&&!names.contains(item.target)){
            missing.push_back(item.target);
            continue;
        }
        track.channel=size_t(named(names,item.target,digits?"digit":"expression"));
        out.emplace_back(std::move(track));
    }
}
float evaluateScalar(const ScalarTrack& curve,float base,float t) {
    float value=base;
    bracket(curve.keys,t,[&](const auto& a,const auto& b,float u) {
        value=glm::mix(a.value,b.value,u);
    });
    return curve.additive?base+value*curve.weight:glm::mix(base,value,curve.weight);
}
void locomotion(const Locomotion& src,CharacterPose& pose) {
    const vec3 origin=pose.feet;
    const quat basis=glm::angleAxis(pose.yaw,Y);
    const float scale=pose.height/src.referenceHeight;
    auto world=[&](vec3 x){return origin+basis*(x*scale);};
    pose.maxPelvisDrop=scale*src.maxDrop;
    pose.pelvisCompensation=src.compensation;
    bracket(src.root,pose.time,[&](const RootKey& a,const RootKey& b,float t){
        pose.feet=world(interpolate(src.root,a,b,t,[](const RootKey& k){return k.position;}));
        pose.yaw+=interpolate(src.root,a,b,t,[](const RootKey& k){return k.yaw;});
        pose.pelvisOffset+=interpolate(src.root,a,b,t,[](const RootKey& k){return k.pelvis;})*scale;
    });
    for(int side=0;side<2;++side) {
        auto& f=side?pose.leftFoot:pose.rightFoot;
        bracket(src.feet[side],pose.time,[&](const FootKey& x,const FootKey& y,float t){
            f.authored=true;
            const auto& a=x.target;
            const auto& b=y.target;
            const float blend=a.plant?0:t;
            const auto& keys=src.feet[side];
            f.position=world(interpolate(keys,x,y,blend,[](const FootKey& key){return key.target.position;}));
            f.rotation=glm::normalize(basis*interpolateRotation(keys,x,y,blend,
                [](const FootKey& key){return key.target.rotation;}));
            f.weight=glm::mix(a.weight,b.weight,blend);
            f.rotationWeight=glm::mix(a.rotationWeight,b.rotationWeight,blend);
            f.plant=a.plant;
            f.kneeWeight=glm::mix(a.kneeWeight,b.kneeWeight,t);
            const auto poleA=a.kneeWeight>0?a.kneeTarget:b.kneeTarget;
            const auto poleB=b.kneeWeight>0?b.kneeTarget:a.kneeTarget;
            f.kneeTarget=world(glm::mix(poleA,poleB,t));
        });
    }
}
Json quaternion(quat q) { return Json::array({q.x,q.y,q.z,q.w}); }
Json vector(vec3 v) {return Json::array({v.x,v.y,v.z});}
void checkAssetPath(const std::string& path) {
    check(!path.empty()&&path[0]!='/'&&path.find('\\')==std::string::npos&&
          path.find(':')==std::string::npos&&path.find('\0')==std::string::npos&&
          path.find("//")==std::string::npos&&path.find("/../")==std::string::npos&&
          !path.starts_with("../")&&(path.ends_with(".glb")||path.ends_with(".gltf")),
          "skeleton asset must be a relative glTF/GLB path with forward slashes");
}
} // namespace

std::optional<std::string> Animation::asset(const wire::SkeletonInput* spec) {
    if(!spec||!spec->asset)return std::nullopt;
    checkAssetPath(*spec->asset);
    return spec->asset;
}

CharacterImportOptions Animation::importOptions(const wire::SkeletonInput* spec) {
    CharacterImportOptions options;
    if(spec){
        options.refineHandDetail=spec->handDetail==wire::HandDetail::Closeup;
        options.stabilizeHandSkin=spec->stabilizeHandSkin;
    }
    return options;
}

Animation::SkinSlot Animation::skinSlot(const Character& character,size_t index) {
    const auto& d=*character.data().asset;
    check(index<d.slots.size(),"Invalid imported skin slot");
    const auto& slot=d.slots[index];
    return {d.nodes[slot.node].name,position(glm::inverse(slot.inverseBind))};
}
Json Animation::inspect(const Character& character) {
    const auto& d=*character.data().asset;
    Json output{
        {"format","studio-rig"},{"version",1},{"units","metres"},
        {"jointSpace","parent-local, XYZW rotations, native scale"},
        {"height",d.nativeHeight},{"footAnchor",vector(d.anchor)},
        {"vertices",d.vertices.size()},{"triangles",d.indices.size()/3},
        {"morphs",d.morphNames},{"importedMorphs",d.importedMorphs},{"sparseDeltas",d.deltas.size()},
        {"skinSlots",d.slots.size()},{"auxiliarySlots",d.extra.size()+d.waist.helpers.size()},
        {"sleeves",{{"right",d.sleeveCount[0]},{"left",d.sleeveCount[1]},
                    {"rightPeak",d.sleeveLeak[0]},{"leftPeak",d.sleeveLeak[1]}}},
        {"waist",{{"helpers",d.waist.helpers.size()},{"strength",d.waist.strength},
                  {"probeTriangles",d.waist.tested},{"probeReversed",d.waist.folded}}},
        {"rightIK",d.arms[0].available()},{"leftIK",d.arms[1].available()},
        {"oppositionSlots",{{"right",d.arms[0].oppositionSlots},{"left",d.arms[1].oppositionSlots}}},
        {"clips",Json::array()},{"joints",Json::array()}
    };
    for(int side=0;side<2;++side) {
        const auto& leg=d.legs[side];
        auto& out=output[side?"leftLeg":"rightLeg"];
        out["available"]=leg.available();
        if(!leg.available())continue;
        out["hip"]=d.nodes[leg.hip].name;
        out["knee"]=d.nodes[leg.knee].name;
        out["ankle"]=d.nodes[leg.ankle].name;
        out["length"]=glm::distance(position(d.nodes[leg.hip].bind),position(d.nodes[leg.knee].bind))+
                      glm::distance(position(d.nodes[leg.knee].bind),position(d.nodes[leg.ankle].bind));
        out["sole"]=vector(point(d.nodes[leg.ankle].bind,leg.center));
        out["shoeLength"]=leg.length;
        out["shoeWidth"]=leg.width;
    }
    for(size_t i=0;i<d.clips.size();++i) {
        const auto& c=d.clips[i];
        output["clips"].push_back({{"index",i},{"name",c.name},{"duration",c.duration},{"keysBegin",d.motions[i].start}});
    }
    // Character::skinMatrices also contains derived corrections after the
    // imported rows. Those rows are counted but have no glTF joint name.
    auto& skin=output["skin"];
    skin["joints"]=character.skinMatrices().size();
    auto& rows=skin["slots"]=Json::array();
    std::unordered_set<int> resolved;
    for(size_t i=0;i<d.slots.size();++i){
        const auto slot=skinSlot(character,i);
        rows.push_back({{"name",slot.name},{"pivot",vector(slot.pivot)}});
        resolved.insert(d.slots[i].node);
    }
    for(const int i:d.order) {
        const auto& n=d.nodes[i];
        const auto& q=n.rest.rot;
        const auto up=unit(vec3(n.bind[1]),Y);
        const auto z=unit(glm::cross(vec3(n.bind[0]),up),Z);
        const auto basis=glm::angleAxis(d.facing,Y)*glm::quat_cast(mat3(glm::cross(up,z),up,z));
        output["joints"].push_back({
            {"node",i},{"name",n.name},{"parent",n.parent},{"skinJoint",resolved.contains(i)},
            {"translation",vector(n.rest.pos)},{"rotation",quaternion(q)},{"basis",quaternion(glm::normalize(basis))},
            {"scale",vector(n.rest.scale)},{"bindPosition",vector(position(n.bind))}
        });
    }
    return output;
}

Json Animation::inspectMotion(const std::filesystem::path& source) {
    const auto d=importMotionSet(source);
    Json out{{"format","studio-motion"},{"version",1},{"clips",Json::array()},{"joints",Json::array()}};
    for(size_t i=0;i<d->clips.size();++i) {
        const auto& clip=d->clips[i];
        out["clips"].push_back({{"index",i},{"name",clip.name},{"duration",clip.duration},
                              {"keysBegin",d->motions[i].start},{"channels",d->motions[i].tracks.size()}});
    }
    for(int i:d->order) {
        const auto& n=d->nodes[i];
        out["joints"].push_back({{"node",i},{"name",n.name},{"parent",n.parent},
                                 {"rotation",quaternion(n.rest.rot)},{"translation",vector(n.rest.pos)},
                                 {"scale",vector(n.rest.scale)},{"bindPosition",vector(position(n.bind))}});
    }
    return out;
}

void Animation::compile(const wire::SkeletonInput* input,double duration,const Character& character,const Resolve& resolve) {
    if(!input){binding_.reset();missingExpressions_.clear();return;}
    const auto& d=*character.data().asset;
    const auto& spec=*input;
    if(spec.asset)checkAssetPath(*spec.asset);
    check(duration>=.001&&duration<=3600,"invalid skeleton duration");
    auto program=std::make_shared<Program>();
    program->asset=character.data().asset;
    if(spec.locomotion) {
        readLocomotion(program->locomotion,*spec.locomotion,duration);
        for(int side=0;side<2;++side)if(!program->locomotion.feet[side].empty())
            check(d.legs[side].available(),"avatar needs a hip-knee-ankle chain for requested foot track; inspect or remap the rig");
        for(const auto& k:program->locomotion.root) if(glm::dot(k.pelvis,k.pelvis)>0)
            check(d.pelvisJoint!=none,"avatar has no shared pelvis for the requested offset");
    }
    Named names,clipNames;
    for(size_t i=0;i<d.nodes.size();++i) insert(names,d.nodes[i].name,int(i));
    for(size_t i=0;i<d.clips.size();++i) insert(clipNames,d.clips[i].name,int(i));
    std::unordered_map<std::string,std::shared_ptr<const MotionSource>> sources;
    std::unordered_map<std::string,Named> sourceClips;
    if(spec.sources) {
        const auto& catalog=*spec.sources;
        check(bool(resolve),"a motion source needs an asset path resolver");
        for(const auto& item:catalog) {
            check(!sources.contains(item.id),"duplicate motion source id");
            checkAssetPath(item.asset);
            SourceSettings settings;
            settings.id=item.id;
            settings.file=resolve(std::filesystem::path(std::u8string(item.asset.begin(),item.asset.end())));
            if(item.joints)settings.joints.assign(item.joints->begin(),item.joints->end());
            if(item.root)settings.root=*item.root;
            settings.scale=item.scale;
            settings.yaw=item.yaw;
            settings.translation=item.translation;
            settings.ozz=item.sampler==wire::MotionSampler::Ozz;
            auto& source=sources[settings.id];
            source=mapMotion({d.nodes,d.arms,d.legs,d.pelvisJoint,d.facing},settings);
            auto& lookup=sourceClips[settings.id];
            auto& clips=source->data->clips;
            for(size_t i=0;i<clips.size();++i)insert(lookup,clips[i].name,int(i));
        }
    }
    if(spec.clips) {
        const auto& inputs=*spec.clips;
        program->layers.reserve(inputs.size());
        for(const auto& item:inputs) {
            auto& layer=program->layers.emplace_back();
            std::shared_ptr<const MotionSource> source;
            if(item.source) {
                auto found=sources.find(*item.source);
                if(found==sources.end())error("unknown motion source '"+*item.source+"'");
                source=found->second;
            }
            if(item.rootMotion)check(bool(source),"rootMotion requires a motion source");
            layer.rootMode=item.rootMotion.value_or(RootMode::Bone);
            const auto& choices=source?source->data->clips:d.clips;
            if(const auto* index=std::get_if<std::uint32_t>(&item.clip)) {
                check(*index<choices.size(),"clip index out of range. Inspect the selected motion asset.");
                layer.clip=int(*index);
            }else layer.clip=named(source?sourceClips.at(source->id):clipNames,std::get<std::string>(item.clip),"clip");
            layer.start=float(item.start);
            layer.end=float(item.end);
            check(item.end<=duration&&layer.end>layer.start,"skeleton clip ends before it begins, after the take, or has no duration");
            check(item.fadeIn<=duration&&item.fadeOut<=duration,"clip fade exceeds duration");
            layer.offset=item.offset;
            layer.speed=item.speed;
            layer.weight=item.weight;
            layer.fadeIn=float(item.fadeIn);
            layer.fadeOut=float(item.fadeOut);
            check(layer.fadeIn+layer.fadeOut<=layer.end-layer.start+1.e-5f,"clip fades exceed clip interval");
            layer.additive=item.mode==wire::ClipBlendMode::Additive;
            layer.loop=item.loop;
            layer.includeEnd=item.includeEnd;
            if(item.mask) {
                const auto& mask=*item.mask;
                check(mask.size()<=d.nodes.size(),"invalid mask root list");
                std::vector<bool> enabled(d.nodes.size());
                std::unordered_set<int> seen;
                for(const auto& value:mask) {
                    int root=named(names,value,"mask root");
                    check(seen.insert(root).second,"duplicate bone mask root");
                    const auto& n=d.nodes[root];
                    for(int i=n.begin;i<n.end;++i) enabled[d.order[i]]=true;
                }
                for(int n:d.order) if(enabled[n])layer.mask.push_back(n);
            } else layer.mask=d.order;
            if(source)bindLayer(layer,source,d.nodes);
        }
    }
    for(const auto& [id,source]:sources) {
        if(std::none_of(program->layers.begin(),program->layers.end(),[&](const Layer& layer){
             return layer.imported&&layer.imported->source==source;
        }))error("unused motion source '"+id+"'");
    }
    extractRootMotion(*program);
    size_t totalKeys=0;
    if(spec.bones) {
        std::unordered_set<int> seen;
        program->bones.reserve(spec.bones->size());
        for(const auto& item:*spec.bones) {
            auto& bone=program->bones.emplace_back();
            bone.node=named(names,item.joint,"bone");
            check(seen.insert(bone.node).second,"duplicate local bone track");
            bone.weight=item.weight;
            bone.additive=item.mode==wire::ClipBlendMode::Additive;
            bone.actorSpace=item.space==wire::RigSpace::Actor;
            check(!bone.actorSpace||bone.additive,"actor-space tracks must be additive");
            totalKeys+=item.keys.size();
            check(totalKeys<=65536,"invalid skeleton key count");
            bone.keys.reserve(item.keys.size());
            float prev=-1;
            for(const auto& key:item.keys) {
                prev=keyTime(key.t,duration,prev);
                bone.keys.push_back({prev,readQuaternion(key.value),key.ease});
            }
        }
    }
    std::vector<std::string> missing;
    if(spec.expressions) {
        Named expressions;
        for(size_t i=0;i<d.morphNames.size();++i)insert(expressions,d.morphNames[i],int(i));
        readScalars(*spec.expressions,expressions,program->expressions,duration,totalKeys,missing);
    }
    if(spec.fingers) {
        Named digits;
        int id=0;
        for(auto side:{"right.","left."})for(auto digit:{"thumb","index","middle","ring","little"})
            insert(digits,std::string(side)+digit,id++);
        readScalars(*spec.fingers,digits,program->fingers,duration,totalKeys,missing);
        for(auto& f:program->fingers)
            check(d.arms[f.channel/5].available(),"digit track requires an articulated hand chain");
    }
    std::sort(program->bones.begin(),program->bones.end(),[&](const BoneTrack& a,const BoneTrack& b){
        return d.nodes[a.node].begin<d.nodes[b.node].begin;
    });
    if(program->layers.empty()&&program->bones.empty()&&!program->locomotion.active()&&
       program->expressions.empty()&&program->fingers.empty()) binding_.reset();
    else binding_=std::make_shared<Binding>(std::move(program),character.data().identity);
    missingExpressions_=std::move(missing);
    if(!missingExpressions_.empty())
        std::clog<<("optional_expressions_missing="+Json(missingExpressions_).dump()+
                    " asset="+Json(spec.asset.value_or("")).dump()+"\n");
}

Animation Animation::bind(const Character& actor) const {
    Animation result;
    result.missingExpressions_=missingExpressions_;
    if(binding_){
        const auto& data=actor.data();
        check(binding_->program->asset.lock()==data.asset,"Cannot bind animation to a different rig asset");
        result.binding_=std::make_shared<Binding>(binding_->program,data.identity);
    }
    return result;
}

Json Animation::motionReport() const {
    Json result{{"layers",Json::array()},{"rootKeys",binding_?binding_->program->extracted.size():0}};
    result["missingExpressions"]=missingExpressions_;
    auto& channels=result["expressions"]=Json::object();
    if(!binding_)return result;
    if(auto asset=binding_->program->asset.lock())
        for(const auto& track:binding_->program->expressions)
            channels[asset->morphNames[track.channel]]=track.channel;
    for(const auto& layer:binding_->program->layers)if(layer.imported) {
        const auto* sampler=binding_->sampler(layer);
        const auto& binding=*layer.imported;
        const auto& source=*binding.source;
        const auto& data=*source.data;
        Json mapped=Json::object(),ignored=Json::array();
        for(size_t i=0;i<source.joints.size();++i) {
            const auto& m=source.joints[i];
            if(m.target==none)ignored.push_back(data.nodes[i].name);
            else mapped[data.nodes[i].name]=m.target;
        }
        result["layers"].push_back({
            {"source",source.id},{"index",layer.clip},{"clip",data.clips[layer.clip].name},
            {"channels",binding.channels.size()},{"mapped",mapped},{"unmatched",ignored},
            {"scale",source.scale},{"yaw",source.yaw},{"root",source.root==none?"":data.nodes[source.root].name},
            {"sampler",sampler?"ozz":"native"},{"compressedBytes",sampler?sampler->bytes():0}
        });
    }
    return result;
}

bool Animation::hasFingerTrack(bool left,size_t digit) const {
    return binding_&&digit<5&&std::ranges::any_of(binding_->program->fingers,[&](const ScalarTrack& track){
        return track.channel==(left?5:0)+digit;
    });
}

void Animation::update(Character& character,const CharacterPose& pose) const {
    const auto* program=binding_?binding_->program.get():nullptr;
    if(program&&!pose.bindPose&&(program->locomotion.active()||!program->fingers.empty()||!program->extracted.empty())) {
        check(std::isfinite(pose.time),"invalid locomotion time");
        auto current=pose;
        if(!program->extracted.empty())applyRootMotion(*program,current,character.data().asset->nativeHeight);
        if(program->locomotion.active())locomotion(program->locomotion,current);
        for(const auto& track:program->fingers) {
            bool left=track.channel>=5;
            auto& finger=(left?current.leftFingers:current.rightFingers)[track.channel%5];
            float base=finger<0?(left?current.leftGrip:current.rightGrip):finger;
            finger=saturate(evaluateScalar(track,base,pose.time));
        }
        character.evaluate(current,binding_.get());
    } else character.evaluate(pose,binding_.get());
}

void Character::Data::apply(const Binding& binding,float t) {
    const auto& program=*binding.program;
    auto coverage=[](const Layer& layer,int j) {
        return layer.imported?layer.imported->coverage[j]:vec4(1);
    };
    std::fill(contributions.begin(),contributions.end(),vec4(0));
    for(const auto& layer:program.layers) if(!layer.additive) {
        float w=layerWeight(layer,t);
        if(w>0)for(int j:layer.mask)contributions[j]+=w*coverage(layer,j);
    }
    for(auto& w:contributions)w=glm::max(vec4(0),vec4(1)-w);
    const quat identityRotation(1,0,0,0);
    for(bool additiveMode:{false,true}) {
        for(const auto& layer:program.layers) {
            if(layer.additive!=additiveMode) continue;
            const float w=layerWeight(layer,t);
            if(w<=0) continue;
            const float phase=layer.offset+(t-layer.start)*layer.speed;
            if(layer.imported)sampleLayer(layer,binding.sampler(layer),phase,asset->nodes,mix);
            else sample(layer.clip,phase,layer.loop,mix,mixWeights);
            for(int j:layer.mask) {
                const auto& source=mix[j];
                const auto& node=asset->nodes[j];
                const auto shapeEnd=node.firstShape+node.shapeCount;
                auto& out=local[j];
                if(additiveMode) {
                    const auto& rest=node.rest;
                    if(!layer.imported)for(size_t i=node.firstShape;i<shapeEnd;++i)
                        morphWeights[i]+=w*(mixWeights[i]-asset->restWeights[i]);
                    out.pos+=w*(source.pos-rest.pos);
                    out.rot=glm::normalize(out.rot*glm::slerp(identityRotation,glm::conjugate(rest.rot)*source.rot,w));
                    for(int k=0;k<3;++k) if(std::abs(rest.scale[k])>1.e-8f)
                        out.scale[k]*=glm::mix(1.f,source.scale[k]/rest.scale[k],w);
                } else {
                    // Missing imported channels must leave earlier layers, facial
                    // animation and target bone lengths untouched.
                    const auto present=coverage(layer,j);
                    contributions[j]+=present*w;
                    const auto& total=contributions[j];
                    if(present.w)for(size_t i=node.firstShape;i<shapeEnd;++i)
                        morphWeights[i]=glm::mix(morphWeights[i],mixWeights[i],w/total.w);
                    if(present.x)out.pos=glm::mix(out.pos,source.pos,w/total.x);
                    if(present.z)out.scale=glm::mix(out.scale,source.scale,w/total.z);
                    if(present.y)out.rot=glm::normalize(glm::slerp(out.rot,source.rot,w/total.y));
                }
            }
        }
    }
    for(const auto& track:program.expressions) {
        auto& value=morphWeights[track.channel];
        value=evaluateScalar(track,value,t);
        if(track.channel>=asset->importedMorphs)value=std::clamp(value,-1.f,1.f);
    }
    for(const auto& bone:program.bones) {
        if(bone.actorSpace)continue;
        auto& q=local[bone.node].rot;
        const quat value=at(bone,t);
        q=glm::normalize(bone.additive?q*glm::slerp(identityRotation,value,bone.weight):
                                         glm::slerp(q,value,bone.weight));
    }
}
void Character::Data::actorRotations(const Program& program,float t,quat frame) {
    // Hierarchical order lets the child adjustment follow the parent exactly
    // once, even when differently oriented rigs share a movement score.
    for(const auto& bone:program.bones)if(bone.actorSpace)
        rotate(bone.node,frame*at(bone,t)*glm::conjugate(frame),bone.weight);
}
} // namespace studio
