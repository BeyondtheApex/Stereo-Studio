#include "MotionLibrary.hpp"
#include <cctype>

namespace studio {
using namespace rig;
namespace {
quat asRotation(vec4 xyzw) {
    const float length2=glm::dot(xyzw,xyzw);
    check(length2>1.e-10f && std::isfinite(length2),"zero or invalid rotation");
    xyzw*=1/std::sqrt(length2);
    return quat(xyzw.w,xyzw.x,xyzw.y,xyzw.z);
}
std::string canonical(std::string_view label) {
    std::string out;
    for(unsigned char c : label) if(std::isalnum(c)) out+=char(std::tolower(c));
    return out;
}
void validate(const CharacterPose& p,size_t count) {
    for(int i:{p.clip,p.blendClip}) check(i==-1||(i>=0&&size_t(i)<count),"clip index outside asset");
    for(float f:{p.time,p.height,p.yaw,p.clipBlend,p.playbackSpeed,p.rightWeight,p.leftWeight,p.rightGrip,p.leftGrip,p.lookWeight})
        check(std::isfinite(f),"invalid playback or IK parameter");
    for(float w : {p.rightRotationWeight,p.leftRotationWeight}) check(std::isfinite(w),"invalid orientation weight");
    if (p.rightRotationWeight>0) check(std::isfinite(glm::length(p.rightRotation))&&glm::length(p.rightRotation)>tolerance,"invalid right orientation");
    if (p.leftRotationWeight>0) check(std::isfinite(glm::length(p.leftRotation))&&glm::length(p.leftRotation)>tolerance,"invalid left orientation");
    for(const auto* thumb:{&p.rightThumb,&p.leftThumb}) {
        check(std::isfinite(thumb->weight)&&thumb->weight>=0&&thumb->weight<=1,"invalid thumb weight");
        check(std::isfinite(thumb->flexion)&&thumb->flexion>=0&&thumb->flexion<=1.15f,"invalid thumb flexion");
        if(thumb->weight>0)check(std::isfinite(glm::length(thumb->rotation))&&glm::length(thumb->rotation)>tolerance,
                                 "invalid thumb orientation");
    }
    for(auto controls:{&p.rightFingers,&p.leftFingers})
        for(float v:*controls)check(std::isfinite(v)&&v>=-1&&v<=1,"invalid finger bend");
    const auto& a=p.reach;
    check(a.weight>=0&&a.weight<=1&&a.reserve>=0&&a.reserve<=.2f&&a.softness>=0&&a.softness<=.08f&&
          a.bend>=0&&a.bend<=1&&
          a.turn>=0&&a.turn<=1.5f&&a.shoulder>=0&&a.shoulder<=.7f,"invalid reach assistance");
    check(std::isfinite(p.supportGround),"invalid stance stabilization");
    check(finite(p.torsoRotation)&&std::isfinite(glm::length(p.torsoRotation))&&
          finite(p.rightFootOffset)&&finite(p.leftFootOffset),"invalid post-animation response");
    check(std::isfinite(p.leftSupination)&&std::isfinite(p.rightSupination),"invalid forearm rotation");
    for(auto arc:{p.rightElbowArc,p.leftElbowArc})if(arc)check(std::isfinite(*arc),"invalid pole arc");
    check(finite(p.rightElbowTarget)&&finite(p.leftElbowTarget)&&std::isfinite(p.rightElbowWeight)&&
          std::isfinite(p.leftElbowWeight)&&std::isfinite(p.rightElbowOffset)&&std::isfinite(p.leftElbowOffset),
          "invalid elbow control");
    check(finite(p.pelvisOffset)&&std::isfinite(p.pelvisCompensation)&&std::isfinite(p.maxPelvisDrop)&&
          p.maxPelvisDrop>=0.f,"invalid pelvis control");
    for(const auto* f:{&p.rightFoot,&p.leftFoot}) {
        check(finite(f->position)&&finite(f->kneeTarget)&&std::isfinite(f->weight)&&
              std::isfinite(f->kneeWeight)&&std::isfinite(f->rotationWeight),"invalid foot control");
        if(f->plant||(f->weight>0&&f->rotationWeight>0)) {
            float length=glm::length(f->rotation);
            check(std::isfinite(length)&&length>tolerance,"invalid foot orientation");
        }
    }
    check(p.height>0.001f && p.height<1.e4f,"invalid target height in meters");
    check(std::isfinite(p.time*p.playbackSpeed),"playback time overflow");
    check(finite(p.feet)&&finite(p.rightTarget)&&finite(p.leftTarget)&&finite(p.lookTarget),"invalid world target");
}
}

Character::Character()=default;
Character::~Character()=default;
Character::Character(Character&&) noexcept=default;
Character& Character::operator=(Character&&) noexcept=default;
bool Character::loaded() const noexcept {return bool(data_);}
const Character::Data& Character::data() const {
    check(loaded(),"load a skinned asset before use");
    return *data_;
}
void Character::load(const std::filesystem::path& source) {
    load(source,{});
}
void Character::load(const std::filesystem::path& source,CharacterImportOptions options) {
    CharacterBuilder builder;
    builder.options=options;
    if(options.loadExpressionProfile) {
        auto profile=source;profile.replace_extension(".face.json");
        if(std::filesystem::is_regular_file(profile))builder.expressionProfile=std::move(profile);
    }
    builder.import(source);
    builder.prepare();
    check(builder.inputs.unchanged(),"Character changed while loading");
    data_=std::make_unique<Data>(std::make_shared<const CharacterAsset>(std::move(builder)));
}
Character::Data::Data(std::shared_ptr<const CharacterAsset> source)
    :asset(std::move(source)),local(asset->nodes.size()),mix(local.size()),
     contributions(local.size()),world(local.size()),
     palette(asset->slots.size()+asset->extra.size()+asset->waist.helpers.size()),
     morphWeights(asset->restWeights),mixWeights(asset->restWeights) {
    gaze.original.resize(asset->gaze.nodeCount);
    evaluate({});
}
Character::Imported Character::imported() const { return data().asset; }
const assets::Inputs& Character::dependencies(const Imported& source) {
    check(bool(source),"missing immutable character import");
    return source->inputs;
}
Character Character::instantiate(Imported source) {
    check(bool(source),"missing immutable character import");
    Character actor;
    actor.data_=std::make_unique<Data>(std::move(source));
    return actor;
}
Character Character::instance() const {return instantiate(imported());}
bool Character::sharesAsset(const Character& other) const noexcept {
    return data_&&other.data_&&data_->asset==other.data_->asset;
}
void Character::update(const CharacterPose& pose) { evaluate(pose,nullptr); }
void Character::evaluate(const CharacterPose& pose,const rig::Binding* binding) {
    check(loaded(),"update before load");
    validate(pose,data_->asset->clips.size());
    if(!pose.morphValues.empty()) {
        check(pose.morphValues.size()==data_->asset->morphNames.size(),"morph override count mismatch");
        for(float value:pose.morphValues)check(std::isfinite(value)&&std::abs(value)<=16,"invalid morph override");
    }
    if(binding) check(data_->identity==binding->identity,"rig changed; recompile skeleton on the loaded actor before sampling");
    data_->evaluate(pose,binding);
}
const std::vector<CharacterVertex>& Character::vertices() const {return data().asset->vertices;}
const std::vector<uint32_t>& Character::indices() const {return data().asset->indices;}
const std::vector<CharacterPrimitive>& Character::primitives() const {return data().asset->primitives;}
const std::vector<CharacterMaterial>& Character::materials() const {return data().asset->materials;}
const std::vector<CharacterTexture>& Character::textures() const {return data().asset->textures;}
const std::vector<CharacterClip>& Character::clips() const {return data().asset->clips;}
const std::vector<mat4>& Character::skinMatrices() const {return data().palette;}
const std::vector<CharacterSkinOverride>& Character::skinOverrides() const {return data().asset->overrides;}
glm::vec2 Character::sleeveBlend() const {return data().sleeve;}
mat4 Character::skinMatrix(size_t vertex) const {
    const auto& d=data();
    const auto& v=d.asset->vertices.at(vertex);
    auto blend=[&](const auto& row) {
        mat4 m=d.palette[row.joints[0]]*row.weights[0];
        for(int i=1;i<4;++i)if(row.weights[i]>0)m+=d.palette[row.joints[i]]*row.weights[i];
        return m;
    };
    auto m=blend(v);
    const float amount=v.uv.w==0?0:d.sleeve[v.uv.w<0?1:0];
    if(amount>0) {
        auto other=blend(d.asset->overrides.at(size_t(std::abs(v.uv.w))-1));
        m+=(other-m)*amount;
    }
    return m;
}
const std::vector<glm::uvec2>& Character::morphRanges() const {return data().asset->morphRanges;}
const std::vector<CharacterDelta>& Character::morphDeltas() const {return data().asset->deltas;}
const std::vector<float>& Character::morphWeights() const {return data().morphWeights;}
const std::vector<std::string>& Character::morphNames() const {return data().asset->morphNames;}
vec3 Character::rightHand() const {return data().palm(data().asset->arms[0]);}
vec3 Character::leftHand() const {return data().palm(data().asset->arms[1]);}
quat Character::rightPalmRotation() const {return data().orientation(data().asset->arms[0]);}
quat Character::leftPalmRotation() const {return data().orientation(data().asset->arms[1]);}
vec3 Character::rightShoulder() const {return data().joint(data().asset->arms[0].upper);}
vec3 Character::leftShoulder() const {return data().joint(data().asset->arms[1].upper);}
vec3 Character::rightElbow() const {return data().joint(data().asset->arms[0].lower);}
vec3 Character::leftElbow() const {return data().joint(data().asset->arms[1].lower);}
vec3 Character::rightWrist() const {return data().joint(data().asset->arms[0].hand);}
vec3 Character::leftWrist() const {return data().joint(data().asset->arms[1].hand);}
bool Character::rightArmAvailable() const {return data().asset->arms[0].available();}
bool Character::leftArmAvailable() const {return data().asset->arms[1].available();}

LegPose Character::rightLeg() const {return data().state[0];}
LegPose Character::leftLeg() const {return data().state[1];}
vec3 Character::root() const {return data().root;}
float Character::rootYaw() const {return data().rootYaw;}
const ReachAdjustment& Character::reachAdjustment() const {return data().adjustment;}
vec3 Character::pelvis() const {return data().joint(data().asset->pelvisJoint);}
float Character::pelvisCorrection() const {return data().drop;}

void CharacterBuilder::prepare() {
    std::vector<std::string> names;
    names.reserve(nodes.size());
    for(const auto& node:nodes) names.push_back(canonical(node.name));
    auto find=[&](std::initializer_list<std::string> suffixes)->int {
        for(const auto& suffix:suffixes) {
            for(size_t i=0;i<names.size();++i) if(names[i].ends_with(suffix)) return int(i);
        }
        return none;
    };
    auto bind=[&](int node){return position(nodes[node].bind);};
    // Bounds use the actual bind palette, not the accessor bounds of a single primitive.
    for(auto& slot:slots) palette.push_back(nodes[slot.node].bind*slot.inverseBind);
    vec3 low{std::numeric_limits<float>::max()}, high=-low;
    for(const auto& v:vertices) {
        vec3 p{};
        for(int j=0;j<4;j++) if(v.weights[j]>0) p+=vec3(palette[v.joints[j]]*v.position)*v.weights[j];
        check(finite(p),"non-finite bind vertex");
        low=glm::min(low,p); high=glm::max(high,p);
    }
    nativeHeight=high.y-low.y;
    check(nativeHeight>0.0001f&&nativeHeight<=1.e6f,"character needs a nonzero vertical extent");
    const int lf=find({"leftfoot","lfoot","footl","leftankle"});
    const int rf=find({"rightfoot","rfoot","footr","rightankle"});
    anchor=lf!=none&&rf!=none ? (bind(lf)+bind(rf))*0.5f : (high+low)*0.5f;
    anchor.y=low.y;
    for(int side=0;side<2;++side) {
        auto& a=arms[side];
        a.side=side ? 1:-1;
        std::string full=side?"left":"right", s=side?"l":"r";
        auto& leg=legs[side];
        leg.side=a.side;
        leg.hip=find({full+"upleg",full+"upperleg",full+"thigh","thigh"+s,s+"thigh",full+"hip"});
        leg.knee=find({full+"leg",full+"lowerleg",full+"knee",full+"calf","calf"+s,s+"calf","shin"+s});
        leg.ankle=side?lf:rf;
        leg.toe=find({full+"toebase",full+"toes",full+"toe","toe"+s,"ball"+s});
        a.upper=find({full+"arm",full+"upperarm",s+"upperarm","upperarm"+s,s+"uparm"});
        a.lower=find({full+"forearm",full+"lowerarm",s+"lowerarm","lowerarm"+s,s+"forearm","forearm"+s});
        a.hand=find({full+"hand",s+"hand","hand"+s,full+"wrist","wrist"+s});
        a.clavicle=find({full+"shoulder","clavicle"+s,s+"shoulder",full+"clavicle"});
        if(!a.available()) continue;
        auto contains=[&](int parent,int child) {
            return nodes[parent].begin<nodes[child].begin&&nodes[child].begin<nodes[parent].end;
        };
        if(!contains(a.upper,a.lower)||!contains(a.lower,a.hand)||
           glm::distance(bind(a.upper),bind(a.lower))<nativeHeight*0.01f||
           glm::distance(bind(a.lower),bind(a.hand))<nativeHeight*0.01f) {
            a.hand=a.lower=a.upper=none;
        }
    }
    pelvisJoint=find({"hips","pelvis"});
    if(pelvisJoint==none&&legs[0].hip!=none&&legs[1].hip!=none){
        int parent=nodes[legs[0].hip].parent;
        if(parent==nodes[legs[1].hip].parent)pelvisJoint=parent;
    }
    spine=find({"upperchest","chest","spine2","spine","spine01"});
    head=find({"head"});
    if(arms[0].available()&&arms[1].available()) {
        auto lr=bind(arms[1].upper)-bind(arms[0].upper);
        facing=std::atan2(lr.z,lr.x);
    }
    for(auto& leg:legs) if(leg.available()) prepareFoot(leg);
    prepareMorphs();
    prepareGaze();
    prepareReach();
    for(auto& a:arms) if(a.available()) prepareHand(a);
    for(auto& a:arms) if(a.available()) prepareOpposition(a);
    prepareWaist();
    prepareSleeves();
    if(options.refineHandDetail)prepareHandDetail();
    prepareHandCoverage();
}

vec4 Track::sample(float t) const {
    const size_t step=curve==Curve::Hermite?3:1;
    auto value=[&](size_t i){return values[i*step+step/2];};
    if(t<=time.front()) return value(0);
    if(t>=time.back()) return value(time.size()-1);
    const size_t b=size_t(std::upper_bound(time.begin(),time.end(),t)-time.begin());
    const size_t a=b-1;
    const auto l=value(a),r=value(b);
    if(curve==Curve::Step) return l;
    const float dt=time[b]-time[a];
    const float s=(t-time[a])/dt;
    if(curve==Curve::Hermite) {
        const float s2=s*s;
        // glTF tangents are time derivatives, not polynomial coefficients.
        return (1+s2*(2*s-3))*l+(s2*(3-2*s))*r+
               dt*((s*(s-1)*(s-1))*values[3*a+2]+(s2*(s-1))*values[3*b]);
    }
    if(kind==Property::Rotation) {
        const quat q=glm::slerp(asRotation(l),asRotation(r),s);
        return vec4(q.x,q.y,q.z,q.w);
    }
    return glm::mix(l,r,s);
}

void Character::Data::sample(int clip,float t,bool loop,std::vector<Transform>& output,std::vector<float>& weights) const {
    std::copy(asset->restWeights.begin(),asset->restWeights.end(),weights.begin());
    for(size_t i=0;i<asset->nodes.size();i++) output[i]=asset->nodes[i].rest;
    if(clip<0) return;
    const auto& m=asset->motions[clip];
    const float duration=asset->clips[clip].duration;
    if(loop && duration>0) {
        t=std::fmod(t,duration);
        if(t<0) t+=duration;
    } else t=std::clamp(t,0.f,duration);
    t+=m.start;
    for(const auto& track:m.tracks) {
        Transform& tr=output[track.node];
        const vec4 v=track.sample(t);
        switch(track.kind) {
        case Property::Weight: weights[track.shape]=v.x;break;
        case Property::Position: tr.pos=vec3(v); break;
        case Property::Scale: tr.scale=vec3(v); break;
        case Property::Rotation: tr.rot=asRotation(v); break;
        }
    }
}

void Character::Data::rotate(int index,quat q,float influence) {
    if(index==none||influence<=0.f) return;
    if(influence<1) q=glm::slerp(quat(1,0,0,0),q,influence);
    const mat4 M=rotateAt(joint(index),glm::normalize(q));
    const auto& n=asset->nodes[index];
    for(int i=n.begin;i<n.end;++i) world[asset->order[i]]=M*world[asset->order[i]];
}

void Character::cacheArms(bool enabled){
    check(loaded(),"load an actor before selecting arm caching");
    auto& d=*data_;
    if(!enabled){d.armCache.reset();return;}
    if(d.armCache)return;
    auto saved=std::make_unique<Data::ArmCache>();
    auto& asset=*d.asset;
    for(int side:{0,1}){
        const auto& a=asset.arms[side];
        if(!a.available())continue;
        const auto& n=asset.nodes[a.upper];
        auto contains=[&](int j){
            return j!=none&&asset.nodes[j].begin>=n.begin&&asset.nodes[j].begin<n.end;
        };
        // Keep the full solve for unusual rigs with overlapping arm trees,
        // a disconnected digit, or another major body chain under an arm.
        const auto other=asset.arms[1-side].upper;
        if(other!=none){
            const auto& opposite=asset.nodes[other];
            if(n.begin<opposite.end&&opposite.begin<n.end)continue;
        }
        if(!contains(a.hand)||!contains(a.lower)||contains(asset.head)||contains(asset.spine)||
           contains(asset.pelvisJoint)||contains(asset.legs[0].hip)||contains(asset.legs[1].hip)||
           std::ranges::any_of(a.fingers,[&](const auto& f){return !contains(f.joint);}))continue;
        auto& savedArm=saved->limbs[side];
        savedArm.rest.resize(size_t(n.end-n.begin));
        for(uint32_t i=0;i<asset.slots.size();++i)
            if(contains(asset.slots[i].node))savedArm.slots.push_back(i);
    }
    d.armCache=std::move(saved);
}

void Character::Data::saveArmPose(const CharacterPose& p,quat frame){
    auto& base=*armCache;
    // Morph inputs are a borrowed span. The resolved weights already live
    // on the instance and redirecting an arm never reads the caller's span.
    base.pose=p;base.pose.morphValues={};base.frame=frame;
    for(int i:{0,1}){
        auto& part=base.limbs[i];
        if(part.rest.empty())continue;
        const auto begin=asset->nodes[asset->arms[i].upper].begin;
        for(size_t j=0;j<part.rest.size();++j)part.rest[j]=world[asset->order[begin+j]];
    }
}

void Character::Data::finishArm(const Arm& a,const CharacterPose& p,quat frame){
    const bool left=a.side>0;
    const float w=saturate(left?p.leftWeight:p.rightWeight);
    if(w>0)solveArm(a,left?p.leftTarget:p.rightTarget,frame,w,ArmGoal::Palm,p.reach.softness*p.reach.weight,
                    saturate(left?p.leftSupination:p.rightSupination));
    const float orientWeight=saturate(left?p.leftRotationWeight:p.rightRotationWeight);
    if(orientWeight>0)orient(a,left?p.leftRotation:p.rightRotation,frame,orientWeight,w);
    grip(a,saturate(left?p.leftGrip:p.rightGrip),left?p.leftFingers:p.rightFingers);
}

bool Character::redirectArm(bool left,const CharacterPose& endpoint){
    if(!data_||!data_->armCache||!data_->armCache->ready||endpoint.reach.weight>0)return false;
    auto& d=*data_;
    auto& base=*d.armCache;
    const int side=left?1:0;
    const auto& part=base.limbs[side];
    if(part.rest.empty())return false;
    const auto target=left?endpoint.leftTarget:endpoint.rightTarget;
    const float weight=left?endpoint.leftWeight:endpoint.rightWeight;
    const auto rotation=left?endpoint.leftRotation:endpoint.rightRotation;
    const float turn=left?endpoint.leftRotationWeight:endpoint.rightRotationWeight;
    const float supination=left?endpoint.leftSupination:endpoint.rightSupination;
    check(finite(target)&&std::isfinite(weight)&&std::isfinite(turn)&&std::isfinite(supination),"invalid reach endpoint");
    if(turn>0)check(std::isfinite(glm::length(rotation))&&glm::length(rotation)>tolerance,"invalid reach rotation");
    auto& p=base.pose;
    (left?p.leftTarget:p.rightTarget)=target;
    (left?p.leftWeight:p.rightWeight)=weight;
    (left?p.leftRotation:p.rightRotation)=rotation;
    (left?p.leftRotationWeight:p.rightRotationWeight)=turn;
    (left?p.leftSupination:p.rightSupination)=supination;
    const auto& a=d.asset->arms[side];
    const auto begin=d.asset->nodes[a.upper].begin;
    for(size_t j=0;j<part.rest.size();++j)d.world[d.asset->order[begin+j]]=part.rest[j];
    d.finishArm(a,p,base.frame);
    for(auto i:part.slots){
        const auto& slot=d.asset->slots[i];
        d.palette[i]=d.world[slot.node]*slot.inverseBind;
    }
    d.updateDigits(p,side);
    d.updateSleeves(false);
    return true;
}

void Character::Data::evaluate(const CharacterPose& p,const Binding* binding) {
    if(armCache)armCache->ready=false;
    adjustment={};
    elbows[0]={p.rightElbowTarget,saturate(p.rightElbowWeight),p.rightElbowArc,p.rightElbowOffset};
    elbows[1]={p.leftElbowTarget,saturate(p.leftElbowWeight),p.leftElbowArc,p.leftElbowOffset};
    float t=p.time*p.playbackSpeed;
    float blend=saturate(p.clipBlend);
    float idle=p.bindPose?0.0f:glm::mix(p.clip==-1?1.f:0.f,p.blendClip==-1?1.f:0.f,blend);
    sample(p.bindPose?-1:p.clip,t,p.loop,local,morphWeights);
    if(blend>0&&!p.bindPose) {
        sample(p.blendClip,t,p.loop,mix,mixWeights);
        for(size_t i=0;i<morphWeights.size();++i)
            morphWeights[i]=glm::mix(morphWeights[i],mixWeights[i],blend);
        for(size_t i=0;i<asset->nodes.size();++i) {
            auto& a=local[i]; const auto& b=mix[i];
            a.pos=glm::mix(a.pos,b.pos,blend);
            a.scale=glm::mix(a.scale,b.scale,blend);
            a.rot=glm::normalize(glm::slerp(a.rot,b.rot,blend));
        }
    }
    const float scale=p.height/asset->nativeHeight;
    const quat frame=glm::angleAxis(p.yaw,Y), normalized=glm::angleAxis(p.yaw+asset->facing,Y);
    const mat4 object=glm::translate(mat4(1),p.feet)*glm::mat4_cast(normalized)*
                      glm::scale(mat4(1),vec3(scale))*glm::translate(mat4(1),-asset->anchor);
    const auto rebuild=[&] {
        for(int i:asset->order) {
            int parent=asset->nodes[i].parent;
            world[i]=(parent==none?object:world[parent])*local[i].matrix();
        }
    };
    rebuild();
    if(!p.bindPose) {
        t=std::fmod(t,10000.0f);
        const auto breath=std::sin(1.65f*t);
        if(idle>0.f) {
            rotate(asset->spine,glm::angleAxis(0.018f*breath,frame*X)*glm::angleAxis(0.017f*std::sin(0.92f*t),Y),idle);
            rotate(asset->head,glm::angleAxis(-0.016f*breath+0.026f,frame*X)*
                        glm::angleAxis(0.038f*std::sin(0.77f*t),Y),idle);
        }
        if(idle>0) {
            for(auto& a:asset->arms) if(a.available()) {
                const float reach=glm::distance(joint(a.upper),joint(a.lower))+
                                  glm::distance(joint(a.lower),joint(a.hand))+
                                  glm::distance(joint(a.hand),palm(a));
                const vec3 target=joint(a.upper)+frame*vec3(0.178f*float(a.side),
                    -0.930f,0.189f+0.019f*std::sin(1.15f*t+float(a.side)))*reach;
                solveArm(a,target,frame,idle,ArmGoal::Rest);
            }
        }
        if(binding) {
            // Capture procedural pose in local coordinates before playing
            // authored tracks. No asset-space or world-space drift on seek.
            if(idle>0) {
                auto captureLocal=[&](int i) {
                    if(i==none) return;
                    const int parent=asset->nodes[i].parent;
                    mat3 pm=mat3(parent==none?object:world[parent]);
                    if(std::abs(glm::determinant(pm))<1.e-14f) return;
                    mat3 r=glm::inverse(pm)*mat3(world[i]);
                    for(int k=0;k<3;++k) {
                        if(std::abs(local[i].scale[k])<1.e-8f) return;
                        r[k]/=local[i].scale[k];
                    }
                    local[i].rot=glm::normalize(glm::quat_cast(r));
                };
                captureLocal(asset->spine);captureLocal(asset->head);
                for(const auto& a:asset->arms) if(a.available()) {
                    captureLocal(a.upper); captureLocal(a.lower); captureLocal(a.hand);
                }
            }
            apply(*binding,p.time);
            rebuild();
            actorRotations(*binding->program,p.time,frame);
        }
        const float bodyAngle=glm::length(p.torsoRotation);
        if(bodyAngle>tolerance)
            rotate(asset->spine,glm::angleAxis(bodyAngle,frame*(p.torsoRotation/bodyAngle)));
        lowerBody(p,frame);
        if(p.reach.weight>0)assistReach(p,frame);
        if(asset->head!=none&&p.lookWeight>0&&!p.trackEyes) {
            vec3 ray=glm::conjugate(frame)*unit(p.lookTarget-joint(asset->head),frame*Z);
            const float theta=std::clamp(std::atan2(ray.x,ray.z),-0.94f,0.94f);
            const float pitch=std::clamp(-std::asin(std::clamp(ray.y,-1.f,1.f)),-0.34f,0.50f);
            rotate(asset->head,glm::angleAxis(theta,Y)*glm::angleAxis(pitch,frame*X),saturate(p.lookWeight));
        }
        if(armCache)saveArmPose(p,frame);
        for(auto& a:asset->arms)if(a.available())finishArm(a,p,frame);
    }
    if(p.bindPose) lowerBody(p,frame);
    else if(!p.morphValues.empty()) std::copy(p.morphValues.begin(),p.morphValues.end(),morphWeights.begin());
    const auto& slots=asset->slots;
    for(size_t i=0;i<slots.size();++i) palette[i]=world[slots[i].node]*slots[i].inverseBind;
    updateDigits(p);
    updateWaist();
    updateSleeves(p.bindPose);
    recordGaze(p);
    if(armCache)armCache->ready=!p.bindPose&&p.reach.weight<=0;
}

void Character::Data::updateDigits(const CharacterPose& p,int side){
    const auto& slots=asset->slots;
    const auto& extra=asset->extra;
    struct ThumbFrame {size_t parent{SIZE_MAX};mat4 target{1},source{1},distal{1};};
    ThumbFrame frames[2];
    for(size_t i=0;i<extra.size();++i) {
        const auto& ext=extra[i];
        if(side>=0&&int(ext.side>0)!=side)continue;
        const auto& b=ext.bend;
        const auto& a=asset->arms[ext.side>0?1:0];
        const auto& skin=slots[b.parent<slots.size()?b.parent:extra[b.parent-slots.size()].bend.parent];
        float digit=(ext.side>0?p.leftFingers:p.rightFingers)[b.digit];
        float c=p.bindPose?0.f:digit>=0?digit:saturate(ext.side>0?p.leftGrip:p.rightGrip);
        const auto& end=world[a.hand];
        if(ext.original!=none) {
            auto& m=palette[slots.size()+i];
            m=palette[ext.original];
            const auto& thumb=ext.side>0?p.leftThumb:p.rightThumb;
            if(!p.bindPose&&digit<0&&thumb.weight>0) {
                auto& thumbFrame=frames[ext.side>0?1:0];
                if(thumbFrame.parent!=b.parent) {
                    const auto q=orientation(a);
                    const auto swing=glm::slerp(quat(1,0,0,0),glm::normalize(thumb.rotation),thumb.weight);
                    thumbFrame.source=rotateAt(point(end,b.pivot),q*swing*glm::conjugate(q));
                    thumbFrame.target=thumbFrame.source*palette[b.parent];
                    if(thumb.flexion>0){
                        const auto bend=glm::angleAxis(-float(a.side)*thumb.flexion*thumb.weight,q*Z);
                        thumbFrame.distal=thumbFrame.source*rotateAt(point(end,a.thumbHinge),bend)*palette[b.parent];
                    }
                    thumbFrame.parent=b.parent;
                }
                auto result=thumbFrame.target;
                if(ext.distal>0&&thumb.flexion>0)
                    result+=(thumbFrame.distal-result)*ext.distal;
                if(thumb.weight<1)result=result*thumb.weight+(thumbFrame.source*m)*(1-thumb.weight);
                m=ext.influence==1?result:m+(result-m)*ext.influence;
            }
        }
        else if(c==0) palette[slots.size()+i]=palette[b.parent];
        else {
            const mat4 h=b.parent<slots.size() ? end : palette[b.parent]*glm::inverse(skin.inverseBind);
            palette[slots.size()+i]=h*rotateAt(b.pivot,glm::angleAxis(b.angle*c,b.axis))*skin.inverseBind;
        }
    }
}
} // namespace studio
