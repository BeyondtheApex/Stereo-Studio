#include "Internal.hpp"
#include <cctype>
#include <functional>
#include <map>
#include <numbers>
#include <queue>

namespace studio {
using namespace rig;
namespace {
// A horizontal partition assigns the edge of a long finger to its shorter
// neighbour on a fanned hand. Find four tips on the welded scan, then follow
// surface paths to the base. This only runs on a wrist-only mesh at import.
class FingerField {
    static constexpr uint32_t missing=UINT32_MAX;
    std::vector<uint32_t> vertex;
    std::vector<vec3> points;
    std::vector<std::vector<uint32_t>> links;
    std::map<std::array<int,3>,uint32_t> weld;
    std::vector<float> field;
    std::array<vec3,4> tips_{};
    void link(uint32_t i,uint32_t j){
        const auto a=vertex[i],b=vertex[j];
        if(a==missing||b==missing||a==b)return;
        links[a].push_back(b);links[b].push_back(a);
    }
    std::vector<float> distance(uint32_t start) const{
        std::vector<float> dist(points.size(),2);
        using Pair=std::pair<float,uint32_t>;
        std::priority_queue<Pair,std::vector<Pair>,std::greater<Pair>> queue;
        dist[start]=0;queue.emplace(0.f,start);
        while(!queue.empty()){
            const auto [cost,i]=queue.top();queue.pop();
            if(cost>dist[i])continue;
            for(auto j:links[i]){
                auto v=points[j]-points[i];
                v.y*=.55f;
                const float d=cost+glm::length(v);
                if(d<dist[j]){dist[j]=d;queue.emplace(d,j);}
            }
        }
        return dist;
    }
public:
    explicit FingerField(size_t n):vertex(n,missing){}
    void add(size_t id,vec3 p){
        if(p.y<.48f||p.y>1.18f||std::abs(p.x)>.46f||std::abs(p.z)>.36f||!finite(p))return;
        auto q=glm::ivec3(glm::round(p*100000.f));
        auto [it,fresh]=weld.try_emplace(std::array{q.x,q.y,q.z},uint32_t(points.size()));
        if(fresh){points.push_back(p);links.emplace_back();}
        vertex[id]=it->second;
    }
    void solve(std::span<const uint32_t> indices,bool stabilize){
        for(size_t i=0;i<indices.size();i+=3){
            link(indices[i],indices[i+1]);link(indices[i+1],indices[i+2]);link(indices[i+2],indices[i]);
        }
        std::vector<uint32_t> peaks;
        for(uint32_t i=0;i<points.size();++i){
            if(links[i].size()<4||points[i].y<.745f)continue;
            const bool tip=std::ranges::none_of(links[i],[&](auto j){return points[j].y>points[i].y;});
            if(tip)peaks.push_back(i);
        }
        std::ranges::sort(peaks,[&](auto a,auto b){
            return points[a].y==points[b].y?a<b:points[a].y>points[b].y;
        });
        std::array<uint32_t,4> tips{};
        int count=0;
        for(auto id:peaks){
            bool independent=true;
            for(int j=0;j<count;++j)if(std::abs(points[id].x-points[tips[j]].x)<.060f)independent=false;
            if(!independent)continue;
            tips[count++]=id;
            if(count==4)break;
        }
        if(count<4)return;
        std::ranges::sort(tips,[&](auto a,auto b){return points[a].x>points[b].x;});
        // Reject uncertain anatomy. The existing lateral partition remains
        // available on incomplete scans, mittens and very noisy geometry.
        if(points[tips[0]].y<.85f||points[tips[1]].y<.90f||points[tips[2]].y<.83f)return;
        for(int j=0;j<3;++j)if(points[tips[j]].x-points[tips[j+1]].x>.205f)return;
        for(int i=0;i<4;++i)tips_[i]=points[tips[i]];
        std::array<std::vector<float>,4> distances;
        for(int i=0;i<4;++i)distances[i]=distance(tips[i]);
        field.resize(points.size(),-1);
        for(size_t i=0;i<points.size();++i){
            float best=2,second=2;
            int chosen=0,next=0;
            for(int j=0;j<4;++j){
                float cost=distances[j][i];
                if(cost<best){second=best;next=chosen;best=cost;chosen=j;}
                else if(cost<second){second=cost;next=j;}
            }
            if(best>.52f||points[i].x>.205f)continue;
            const float mix=std::abs(chosen-next)==1?.5f*(1-glm::smoothstep(0.f,.16f,second-best)):0.f;
            field[i]=glm::mix(float(chosen),float(next),mix);
            if(stabilize&&field[i]>2.f){
                // A fused scan can assign the little finger to a fold on
                // the far side of the ring finger. Bound that influence
                // smoothly by the distance from its measured tip ray.
                const auto outward=points[i]-tips_[3];
                const float beyond=std::max(0.f,outward.y);
                const float r=std::sqrt(outward.x*outward.x+beyond*beyond);
                field[i]=glm::mix(field[i],2.f,glm::smoothstep(.145f,.195f,r));
            }
        }
    }
    bool active()const{return !field.empty();}
    vec3 tip(int f)const{return tips_[f-1];}
    float lane(size_t index,float initial,float y)const{
        if(field.empty()||vertex[index]==missing)return initial;
        const float d=field[vertex[index]];
        return d<0?initial:glm::mix(initial,d,glm::smoothstep(.58f,.715f,y));
    }
};

vec3 reject(vec3 v,vec3 direction) {
    return v-direction*glm::dot(direction,v);
}
mat3 handFrame(vec3 along, vec3 palm) {
    along=unit(along,-Y);
    vec3 u=unit(reject(palm,along),perpendicular(along));
    return mat3(along,u,glm::cross(along,u));
}
quat between(vec3 from,vec3 to) {
    from=unit(from,-Y); to=unit(to,from);
    float dot=glm::dot(from,to);
    if(dot<-0.999995f) return glm::angleAxis(3.14159265359f,perpendicular(from));
    return glm::normalize(quat(1+dot,glm::cross(from,to)));
}
std::string lower(std::string s) {
    for(char& c:s) c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
bool finger(std::string_view s) {
    for(const char* key:{"thumb","index","middle","ring","little","pinky","finger"})
        if(s.find(key)!=std::string_view::npos) return true;
    return false;
}
}

// The wrist and all its descendants contribute, including procedural
// joints and split influences on two phalanges. Reserve the fourth float
// of the rest normal, independently of pressure, UVs and sleeve overrides.
void CharacterBuilder::prepareHandCoverage() {
    std::vector<int8_t> side(slots.size()+extra.size());
    for(const auto& arm:arms)if(arm.available()){
        const auto& wrist=nodes[arm.hand];
        const int8_t sign=arm.side>0 ? -1 : 1;
        for(size_t i=0;i<slots.size();++i){
            const int node=nodes[slots[i].node].begin;
            if(wrist.begin<=node&&node<wrist.end)side[i]=sign;
        }
        for(size_t i=0;i<extra.size();++i)
            if(extra[i].side==arm.side)side[slots.size()+i]=sign;
    }
    for(auto& v:vertices){
        float right=0,left=0;
        for(int j=0;j<4;++j)if(v.joints[j]<side.size()){
            const auto s=side[v.joints[j]];
            if(s>0)right+=v.weights[j];
            if(s<0)left+=v.weights[j];
        }
        v.normal.w=glm::clamp(right>=left ? right : -left,-1.f,1.f);
    }
}

std::vector<glm::uvec3> Character::handTriangles(bool left) const {
    const auto& mesh=*data().asset;
    if(!mesh.arms[left?1:0].available())return {};
    const auto hand=[&](uint32_t i){
        return left ? mesh.vertices[i].normal.w<=-.5f : mesh.vertices[i].normal.w>=.5f;
    };
    std::vector<glm::uvec3> faces;
    for(size_t i=0;i<mesh.indices.size();i+=3) {
        const auto a=mesh.indices[i],b=mesh.indices[i+1],c=mesh.indices[i+2];
        if(hand(a)||hand(b)||hand(c))faces.push_back({a,b,c});
    }
    return faces;
}

void CharacterBuilder::prepareHand(Arm& a) {
    const float side=float(a.side);
    const auto& hand=nodes[a.hand];
    const vec3 origin=position(hand.bind);
    const auto handInv=glm::inverse(mat3(hand.bind));
    const quat toAsset=glm::angleAxis(-facing,Y);
    const vec3 armAxis=unit(origin-position(nodes[a.lower].bind),-Y);
    vec3 axis=unit(mat3(hand.bind)*Y,armAxis);
    if(glm::dot(axis,armAxis)<0.78f) axis=armAxis;
    // If a hand has finger bones, prefer the middle metacarpal to inferred axes.
    std::vector<int> fingerNodes;
    for(int i=hand.begin+1;i<hand.end;++i) {
        int node=order[i];
        const auto name=lower(nodes[node].name);
        if(!finger(name)) continue;
        if(nodes[node].parent==a.hand&&name.find("middle")!=std::string::npos)
            axis=unit(position(nodes[node].bind)-origin,axis);
        fingerNodes.push_back(node);
    }
    const vec3 inward=toAsset*(-side*X);
    const vec3 palmNormal=unit(reject(inward,axis),perpendicular(axis));
    const vec3 thumb=unit(glm::cross(axis,palmNormal)*(-side),toAsset*Z);
    const vec3 bendAxis=glm::cross(axis,palmNormal);
    a.normal=unit(handInv*palmNormal,X);
    a.thumb=unit(handInv*thumb,Z);
    float length=nativeHeight*0.105f;
    for(int i:fingerNodes) {
        const auto& n=nodes[i];
        if(n.end==n.begin+1) continue;
        const bool isThumb=lower(n.name).find("thumb")!=std::string::npos;
        const vec3 close=isThumb?unit(bendAxis*0.25f-side*palmNormal, bendAxis):bendAxis;
        const auto key=lower(n.name);
        const int digit=isThumb?0:key.find("index")!=std::string::npos?1:
            key.find("ring")!=std::string::npos?3:key.find("little")!=std::string::npos||
            key.find("pinky")!=std::string::npos?4:2;
        a.fingers.push_back({i,unit(glm::inverse(mat3(n.bind))*close,X),isThumb?0.48f:1.05f,digit});
    }
    if(fingerNodes.empty()&&options.refineUnarticulatedHands) {
        // A single wrist bone is common in inexpensive scan rigs. Derive two
        // smooth, weighted finger bends and a thumb bend in hand space. This
        // changes only the skin palette and preserves bind shape exactly.
        std::vector<int> handSlots;
        for(size_t sid=0;sid<slots.size();++sid) if(slots[sid].node==a.hand) handSlots.push_back(int(sid));
        for(int sid:handSlots) {
            const auto& skin=slots[sid];
            const auto base=hand.bind*skin.inverseBind;
            std::vector<float> height;
            for(const auto& v:vertices) {
                if(int(v.joints.x)!=sid||v.weights.x<.45f) continue;
                auto h=glm::dot(vec3(base*v.position)-origin,axis);
                if(h>0&&h<nativeHeight*0.145f) height.push_back(h);
            }
            if(height.size()<16) continue;
            auto pick=height.begin()+static_cast<std::ptrdiff_t>(height.size()*98/100);
            std::nth_element(height.begin(),pick,height.end());
            if(*pick<nativeHeight*0.065f||*pick>nativeHeight*0.14f) continue;
            length=*pick;
            // Estimate the four finger rays in the palm plane. Bounding
            // percentiles reject thumb tips and isolated scan noise.
            FingerField field(vertices.size());
            std::vector<float> lateral;
            for(size_t i=0;i<vertices.size();++i) {
                const auto& v=vertices[i];
                if(int(v.joints.x)!=sid||v.weights.x<.45f)continue;
                const vec3 q=(vec3(base*v.position)-origin)/length;
                const float y=glm::dot(q,axis),z=glm::dot(q,thumb);
                field.add(i,{z,y,glm::dot(q,palmNormal)});
                if(y>.70f&&y<.81f&&z<.194f)lateral.push_back(z);
            }
            field.solve(indices,options.stabilizeHandSkin);
            std::sort(lateral.begin(),lateral.end());
            float lo=-.255f,hi=.19f;
            if(lateral.size()>40) {
                lo=lateral[lateral.size()/50];hi=lateral[lateral.size()*49/50];
                if(hi-lo<.28f||hi-lo>.67f){lo=-.255f;hi=.19f;}
            }
            const uint32_t first=uint32_t(slots.size()+extra.size());
            auto add=[&](size_t parent,vec3 pivot,vec3 line,float angle,int digit) {
                extra.push_back({a.side,Curl{parent,handInv*pivot,unit(handInv*line,X),angle,digit}});
            };
            for(int finger=1;finger<=4;++finger) {
                const auto parent=uint32_t(slots.size()+extra.size());
                if(finger==4&&field.active()){
                    // A narrow or fused web cannot accommodate the same
                    // amount of inward draw as a naturally fanned hand.
                    const float spread=field.tip(3).x-field.tip(4).x;
                    const float fan=glm::smoothstep(.085f,.106f,spread);
                    const float tilt=glm::mix(-.045f,.17f,fan),prox=glm::mix(1.31f,1.13f,fan);
                    const float tip=field.tip(finger).x;
                    const float baseX=tip*.82f;
                    const auto direction=unit(bendAxis+side*palmNormal*tilt,bendAxis);
                    add(sid,(axis*.495f+baseX*thumb)*length,direction,prox,finger);
                    add(parent,(axis*.722f+tip*thumb)*length,bendAxis,1.95f-prox,finger);
                }else{
                    add(sid,axis*(length*.54f),bendAxis,.86f,finger);
                    add(parent,axis*(length*(finger==4?.722f:.774f)),bendAxis,1.09f,finger);
                }
            }
            add(sid,(axis*.40f+thumb*.16f)*length,unit(bendAxis*.5f+side*palmNormal,bendAxis),.72f,0);
            for(size_t i=0;i<vertices.size();++i) {
                auto& v=vertices[i];
                if(int(v.joints.x)!=sid||v.weights.x<.45f) continue;
                const vec3 q=(vec3(base*v.position)-origin)/length;
                const float y=glm::dot(q,axis),z=glm::dot(q,thumb);
                const float start=options.stabilizeHandSkin?.23f:.37f;
                if(y<=start||y>1.18f||(y<=.37f&&z<=.16f))continue;
                const float proximal=glm::smoothstep(.44f,.65f,y);
                const float opposition=glm::smoothstep(.16f,.238f,z)*(1-glm::smoothstep(.725f,.845f,y));
                const float lane=field.lane(i,std::clamp((hi-z)*4.f/(hi-lo)-.5f,0.f,3.f),y);
                const auto index=int(lane);
                const float blend=glm::smoothstep(.18f,.82f,lane-index);
                glm::vec4 weights(0);
                glm::uvec4 joints(uint32_t(sid),0,0,0);
                auto keep=[&](uint32_t joint,float w) {
                    int weakest=0;
                    for(int k=1;k<4;++k)if(weights[k]<weights[weakest])weakest=k;
                    if(w>weights[weakest]) {weights[weakest]=w;joints[weakest]=joint;}
                };
                for(int k=1;k<4;++k)keep(v.joints[k],v.weights[k]);
                // Ease the inferred thumb root into the wrist. Do not pass
                // the released share to the index side of the first web.
                const float flex=options.stabilizeHandSkin?opposition*glm::smoothstep(.23f,.53f,y):opposition;
                const float baseWeight=v.weights.x*(1-opposition)*(1-proximal);
                keep(uint32_t(sid),baseWeight+v.weights.x*(opposition-flex));
                keep(first+8,v.weights.x*flex);
                for(int k=0;k<2&&index+k<4;++k) {
                    const float share=v.weights.x*(1-opposition)*proximal*(k?blend:1-blend);
                    float h=y+(index+k==3?.052f:0.f);
                    const float distal=glm::smoothstep(.69f,.86f,h);
                    const uint32_t joint=first+2*(index+k);
                    keep(joint,share*(1-distal));
                    keep(joint+1,share*distal);
                }
                v.weights=weights/glm::dot(weights,vec4(1));
                v.joints=joints;
            }
        }
    }
    a.center=handInv*(axis*(length*0.369f));
}

quat Character::Data::orientation(const Arm& a) const {
    if(!a.available()) return quat(1,0,0,0);
    const auto orientationMatrix=mat3(world[a.hand]);
    mat3 axes=handFrame(orientationMatrix*a.center,orientationMatrix*a.normal);
    return glm::normalize(glm::quat_cast(mat3(axes[2],axes[0],axes[1])));
}

namespace {
struct ArmSolution { vec3 elbow,forearm; bool reachable; };
constexpr float rollLimit=1.65f;
// Decompose in palm space before blending. Clamping the principal angle after
// slerp jumps from one anatomical limit to the other at the opposite normal.
// Return smoothly towards neutral for an ambiguous, unreachable roll. No
// frame history: an arbitrary seek and a controller sample use the same arc.
quat constrainedGoal(quat current,quat target) {
    quat delta=glm::conjugate(current)*target;
    if(delta.w<0)delta=-delta;
    const float axis2=delta.y*delta.y+delta.w*delta.w;
    if(axis2<.00001f)return current;
    if(std::abs(delta.y)>std::tan(.5f*rollLimit)*delta.w) {
        const float angle=2*std::atan2(delta.y,delta.w);
        const float t=(std::abs(angle)-rollLimit)/(std::numbers::pi_v<float>-rollLimit);
        const float roll=std::copysign(rollLimit*(1-t*t*(2-t)),angle);
        delta=glm::normalize(delta*glm::angleAxis(roll-angle,Y));
    }else if(axis2>=.045f)return target;
    // Antiparallel finger axes admit infinitely many swing planes. Relax
    // the aim within the last 24 degrees before that singularity.
    if(axis2<.045f)delta=glm::slerp(quat(1,0,0,0),delta,glm::smoothstep(.00001f,.045f,axis2));
    return glm::normalize(current*delta);
}
// Weighting the shortest signed angle loses a whole turn when a projected
// pole passes behind the neutral elbow. Use the arm's mirrored bend arc
// in the opposing hemisphere. Interpolate the two candidate directions
// after weighting, so they coincide at both zero and full control.
float poleTurn(float angle,float weight,int side,std::optional<float> reference) {
    constexpr float pi=std::numbers::pi_v<float>;
    if(weight<=0||weight>=1)return angle*weight;
    if(reference) {
        // Lift to the nearest turn around the requested center. A continuous
        // center can follow a pole around the whole bend circle on a seek.
        constexpr double turn=2*std::numbers::pi_v<double>;
        double winding=std::round((double(*reference)-angle)/turn);
        return float(std::remainder((angle+turn*winding)*weight,turn));
    }
    float offset=angle*weight;
    if(angle*side>pi*.5f) {
        float t=glm::smoothstep(.5f*pi,.75f*pi,angle*side);
        float branch=-side*2*pi*weight;
        float x=1-t+t*std::cos(branch),y=t*std::sin(branch);
        if(x*x+y*y>1.e-10f)offset+=std::atan2(y,x);
    }
    return offset;
}

PalmReach palmRange(float upper,float lower) {
    const float safe=tolerance+std::min(upper,lower)*.00025f;
    return {std::abs(upper-lower)+safe,upper+lower-safe};
}

ArmSolution armSolution(const Arm& a,const ElbowControl& elbow,vec3 shoulder,vec3 target,quat frame,
                        float upper,float lower,ArmGoal goal=ArmGoal::Wrist) {
    const auto offset=target-shoulder;
    const auto direction=unit(offset,-Y);
    const auto range=palmRange(upper,lower);
    const float distance=std::clamp(glm::length(offset),range.minimum,range.maximum);
    const float along=(distance*distance+upper*upper-lower*lower)/(2*distance);
    const float bend=std::sqrt(std::max(0.f,upper*upper-along*along));
    // The bend plane is a function of the body frame. A more lateral pole
    // prevents inward elbows when a palm crosses the body midline.
    vec3 pole=frame*vec3(float(a.side)*.63f,-.88f,-.65f);
    vec3 secondary=unit(reject(frame*X*float(a.side),direction),perpendicular(direction));
    const vec3 proposed=reject(pole,direction);
    const float quality=glm::smoothstep(0.f,.34f,glm::length(proposed));
    vec3 elbowOffset=unit(glm::mix(secondary,proposed,quality),secondary);
    if(elbow.weight>0) {
        const vec3 projected=reject(elbow.target-shoulder,direction);
        const auto preferred=unit(projected,elbowOffset);
        const float angle=std::atan2(glm::dot(glm::cross(elbowOffset,preferred),direction),glm::dot(elbowOffset,preferred));
        const float influenceOfPole=elbow.weight*glm::smoothstep(0.f,.025f*upper,glm::length(projected));
        // The underlying relaxed animation is also used as the FK source
        // when blending clips. Only unwrap the requested palm/wrist solve.
        const float turn=goal==ArmGoal::Rest&&!elbow.arc?angle*influenceOfPole:
                         poleTurn(angle,influenceOfPole,a.side,elbow.arc);
        elbowOffset=glm::angleAxis(turn,direction)*elbowOffset;
    }
    // Constraint solvers can deflect a guided reach without replacing the
    // authored pole or changing the relaxed arm used for FK blending.
    if(goal!=ArmGoal::Rest&&elbow.offset!=0)elbowOffset=glm::angleAxis(elbow.offset,direction)*elbowOffset;
    const vec3 elbowGoal=shoulder+along*direction+bend*elbowOffset;
    const vec3 actualGoal=shoulder+distance*direction;
    return {elbowGoal,unit(actualGoal-elbowGoal,direction),std::abs(distance-glm::length(offset))<2.e-6f};
}
}

std::optional<PalmReach> Character::palmReach(bool left,vec3 target) const {
    const auto& d=data();
    const auto& a=d.asset->arms[left?1:0];
    if(!a.available())return std::nullopt;
    const vec3 shoulder=d.joint(a.upper),elbow=d.joint(a.lower),wrist=d.joint(a.hand),palm=d.palm(a);
    const float upper=glm::distance(shoulder,elbow);
    const float lower=glm::distance(elbow,wrist)+glm::distance(wrist,palm);
    if(upper<tolerance||lower<tolerance)return std::nullopt;
    auto range=palmRange(upper,lower);
    range.distance=glm::distance(shoulder,target);
    range.error=glm::distance(palm,target);
    check(std::isfinite(range.error)&&std::isfinite(range.distance),"invalid palm target");
    return range;
}

void Character::Data::orient(const Arm& a,quat target,quat frame,float weight,float reach) {
    const bool keepPalm=reach>0;
    const auto shoulder=joint(a.upper),elbow=joint(a.lower),wrist=joint(a.hand),center=palm(a);
    const float upper=glm::distance(shoulder,elbow),lower=glm::distance(elbow,wrist);
    if(upper<tolerance||lower<tolerance)return;
    const float extension=glm::distance(wrist,center);
    const quat current=orientation(a);
    const auto goal=glm::normalize(glm::slerp(current,constrainedGoal(current,glm::normalize(target)),weight));
    const vec3 desired=goal*Y;
    const auto& pole=elbows[a.side>0?1:0];
    const auto base=unit(wrist-elbow,-Y);
    auto origin=base;
    if(keepPalm){
        const auto natural=armSolution(a,pole,shoulder,center,frame,upper,lower+extension,ArmGoal::Palm).forearm;
        origin=reach>=1?natural:unit(glm::mix(base,natural,reach),base);
    }
    // A partial reach rotates about a point between wrist and palm. Merely
    // switching to a fresh wrist IK plane at the first nonzero key jumps the
    // elbow even for an infinitesimal rotation. Carry the current bend around
    // the new reach axis, then blend onto its guided circle. At full reach
    // the centre of the palm stays fixed for every orientation weight.
    auto compensate=[&](quat candidate){
        const auto fixed=center-extension*(candidate*Y);
        const auto point=reach>=1?fixed:glm::mix(wrist,fixed,reach);
        auto arm=armSolution(a,pole,shoulder,point,frame,upper,lower);
        const float blend=reach*weight;
        if(blend<1){
            const auto ray=unit(point-shoulder,-Y);
            const auto radial=reject(arm.elbow-shoulder,ray);
            const auto start=unit(reject(elbow-shoulder,ray),unit(radial,X));
            const float angle=std::atan2(glm::dot(glm::cross(start,radial),ray),glm::dot(start,radial));
            const auto root=arm.elbow-radial;
            const auto end=arm.elbow+lower*arm.forearm;
            arm.elbow=root+glm::length(radial)*(glm::angleAxis(angle*blend,ray)*start);
            arm.forearm=unit(end-arm.elbow,arm.forearm);
        }
        return arm;
    };
    // Swing the natural palm to the desired finger direction before extracting
    // roll. A roll cap and a forearm share reduce twisting at the sleeve edge.
    const auto swung=between(current*Y,desired)*current;
    const auto u=swung*Z,v=goal*Z;
    const float twist=std::clamp(std::atan2(glm::dot(glm::cross(u,v),desired),glm::dot(u,v)),-rollLimit,rollLimit);
    const quat request=glm::normalize(glm::angleAxis(twist,desired)*swung);
    const auto valid=[&](quat candidate) {
        vec3 arm=origin;
        if(keepPalm) {
            const auto solution=compensate(candidate);
            if(!solution.reachable)return false;
            arm=solution.forearm;
        }
        // Contact controls can request a direction incompatible with the
        // target point. Limit sideways deviation more than flexion/extension.
        const vec3 d=glm::conjugate(candidate)*arm;
        return d.y>.54f&&d.x*d.x/(.48f*.48f)+d.z*d.z/(.81f*.81f)<=1;
    };
    quat chosen=request;
    if(!valid(request)) {
        const auto back=between(desired,origin);
        auto poseAt=[&](float f){return glm::normalize(glm::slerp(back,quat(1,0,0,0),f)*request);};
        float lo=0,hi=1;
        chosen=poseAt(0);
        for(int i=0;i<10;++i) {
            const float mid=.5f*(lo+hi);
            const auto test=poseAt(mid);
            if(valid(test)){lo=mid;chosen=test;}else hi=mid;
        }
    }
    if(keepPalm){
        const auto arm=compensate(chosen);
        rotate(a.upper,between(elbow-shoulder,arm.elbow-shoulder));
        rotate(a.lower,between(joint(a.hand)-joint(a.lower),arm.forearm));
    }
    if(std::abs(twist)>.0001f) {
        const auto arm=unit(joint(a.hand)-joint(a.lower),origin);
        rotate(a.lower,glm::angleAxis(.55f*twist,arm));
    }
    rotate(a.hand,chosen*glm::conjugate(orientation(a)));
}

void Character::Data::solveArm(const Arm& a,vec3 target,quat frame,float influence,ArmGoal goal,float softness,float supination) {
    const bool wristOnly=goal==ArmGoal::Wrist;
    const auto shoulder=joint(a.upper);
    const auto elbow=joint(a.lower);
    const auto wrist=joint(a.hand);
    const float upper=glm::distance(shoulder,elbow);
    const float lower=glm::distance(elbow,wrist)+(wristOnly?0.0f:glm::distance(palm(a),wrist));
    if(upper<tolerance||lower<tolerance) return;
    // A quadratic shoulder on the distance clamp preserves unit speed at
    // entry and reaches zero speed at full extension. Keep the exact clamp
    // available for pins, contacts and curves without assisted reach.
    if(softness>tolerance){
        const float limit=palmRange(upper,lower).maximum;
        const float width=std::min(softness,.2f*std::min(upper,lower));
        const vec3 d=target-shoulder;
        const float distance=glm::length(d);
        if(distance>limit-width&&distance<limit+width){
            const float t=.5f*(limit+width-distance)/width;
            target=shoulder+d*((limit-width*t*t)/distance);
        }
    }
    const auto solution=armSolution(a,elbows[a.side>0?1:0],shoulder,target,frame,upper,lower,goal);
    const auto forearm=solution.forearm;
    rotate(a.upper,between(elbow-shoulder,solution.elbow-shoulder),influence);
    rotate(a.lower,between(joint(a.hand)-joint(a.lower),forearm),influence);
    if(wristOnly) return;
    const auto orientation=mat3(world[a.hand]);
    const mat3 before=handFrame(orientation*a.center,orientation*a.normal);
    const float forward=glm::dot(frame*Z,forearm);
    // Overhand reaching biased every palm toward the ground, putting a
    // tray lift almost exactly on the ambiguous 180 degree wrist branch.
    // Authored supination first releases this bias, preserving roll limits.
    const float pronation=glm::smoothstep(0.05f,.91f,forward)*.85f*(1-supination);
    const vec3 rest=frame*(-X*float(a.side));
    const auto after=handFrame(forearm,glm::mix(rest,-Y,pronation));
    rotate(a.hand,glm::quat_cast(after*glm::transpose(before)),influence);
}

void Character::Data::grip(const Arm& a,float weight,const FingerControls& controls) {
    for(const auto& f:a.fingers) {
        float bend=controls[f.digit]<0?weight:controls[f.digit];
        if(bend>0)rotate(f.joint,glm::angleAxis(f.angle*bend,unit(mat3(world[f.joint])*f.axis,X)));
    }
}
} // namespace studio
