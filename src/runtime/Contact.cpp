#include "Contact.hpp"
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/constants.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cassert>

namespace studio {
namespace {
using glm::vec3;using glm::vec4;using glm::quat;
const vec3 up{0,1,0},forward{0,0,1};
vec3 normal(vec3 v,vec3 fallback){
    float n=glm::dot(v,v);
    return n<1.e-9f?fallback:v/std::sqrt(n);
}
vec3 skin(const CharacterVertex& v,const glm::mat4* palette){
    vec4 p{vec3(v.position),1};
    vec4 world=palette[v.joints.x]*p*v.weights.x;
    for(int j=1;j<4;++j)if(v.weights[j]>0)world+=palette[v.joints[j]]*p*v.weights[j];
    return vec3(world);
}
// Closest point to the origin. Sphere-relative values keep triangle
// arithmetic independent of the actor's distance from the world origin.
vec3 closestPoint(vec3 a,vec3 b,vec3 c){
    const auto ab=b-a,bc=c-b,ca=a-c;
    const auto axis=glm::cross(ab,c-a);
    const float area=glm::dot(axis,axis);
    if(area>1.e-22f&&glm::dot(axis,glm::cross(ab,-a))>=0&&
        glm::dot(axis,glm::cross(bc,-b))>=0&&glm::dot(axis,glm::cross(ca,-c))>=0)
        return axis*(glm::dot(axis,a)/area);
    auto edge=[](vec3 p,vec3 v){
        const float t=std::clamp(-glm::dot(p,v)/std::max(1.e-18f,glm::dot(v,v)),0.f,1.f);
        return p+t*v;
    };
    vec3 best=edge(a,ab);
    for(auto q:{edge(b,bc),edge(c,ca)})if(glm::dot(q,q)<glm::dot(best,best))best=q;
    return best;
}
struct Surface {
    vec3 center{},extent{};
    quat rotation{1,0,0,0};
    float radius=0;
    float gap(vec3 p,vec3& n)const{
        auto d=p-center;
        if(radius>0){n=normal(d,up);return glm::length(d)-radius;}
        auto local=glm::conjugate(rotation)*d;
        vec3 outside=local-glm::clamp(local,-extent,extent);
        if(glm::dot(outside,outside)>1.e-12f){
            float v=glm::length(outside);
            n=rotation*(outside/v);return v;
        }
        auto distances=glm::abs(local)-extent;
        int j=distances.y>distances.x?1:0;
        if(distances.z>distances[j])j=2;
        vec3 axis{};axis[j]=local[j]<0?-1.f:1.f;
        n=rotation*axis;
        return distances[j];
    }
};
// Swing into opposition around the palm-local X axis. The final amount
// closes the thumb across the palm. A scalar curl alone abducts the thumb
// on a scan whose resting thumb lies along the index finger.
constexpr float tipAngle=.70f;
quat opposition(float amount) {
    const vec3 turn{1.49f,.29f,glm::mix(-.90f,.30f,amount)};
    const float angle=glm::length(turn);
    return glm::angleAxis(angle,turn/angle);
}
}
void ContactHand::fitPads(Character& actor,CharacterPose& p) {
    if(!actor.oppositionSlots(false))return;
    const auto& vertices=actor.vertices();
    const auto inv=glm::conjugate(actor.rightPalmRotation());
    const auto center=actor.rightHand();
    std::vector<uint32_t> candidates;
    std::vector<int> digits;
    for(uint32_t i=0;i<vertices.size();++i)if(handVertices[i]) {
        const auto q=inv*(skin(vertices[i],actor.skinMatrices().data())-center);
        if(q.y<-.05f||q.y>.15f||std::abs(q.x)>.088f)continue;
        int d=actor.handDigit(i,false);
        candidates.push_back(i);
        digits.push_back(q.y>=(d==0?.026f:.057f)?d:-1);
    }
    std::vector<SupportCurve> sweep(candidates.size());
    for(int step=0;step<=intervals;++step) {
        const float u=float(step)/intervals;
        p.rightGrip=u;p.rightThumb={opposition(u),1,tipAngle};
        actor.update(p);
        const auto palette=actor.skinMatrices().data();
        for(size_t i=0;i<candidates.size();++i)
            sweep[i].point[step]=inv*(skin(vertices[candidates[i]],palette)-center);
    }
    // Keep extremal samples in several directions across each pad. Include
    // their exact vertex rows in the final world collision projection too.
    std::vector<bool> keep(candidates.size());
    for(int step=0;step<=intervals;step+=3) {
        for(float x:{-.016f,0.f,.016f})for(float depth:{.012f,.028f,.045f})
        for(float radius:{.035f,.065f,.100f}) {
            const vec3 target{x,depth,radius+.011f};
            float dist[6]{1,1,1,1,1,1};
            int chosen[6]{-1,-1,-1,-1,-1,-1};
            for(size_t i=0;i<candidates.size();++i) {
                auto v=sweep[i].point[step]-target;
                const float d=glm::dot(v,v);
                int id=digits[i]+1;
                if(d<dist[id]){dist[id]=d;chosen[id]=int(i);}
            }
            for(auto i:chosen)if(i>=0)keep[i]=true;
        }
    }
    for(size_t i=0;i<candidates.size();++i)if(keep[i]) {
        if(digits[i]<0)heel.push_back(sweep[i].point[intervals*2/5]);
        else {
            pads[digits[i]].push_back(sweep[i]);
            padRows[digits[i]].push_back(candidates[i]);
        }
        if(std::ranges::find(supports,candidates[i])==supports.end())supports.push_back(candidates[i]);
    }
    // The wrist limit can put the centre of a wide grasp behind the
    // metacarpals. Sample that hemisphere separately from the curl fit.
    std::vector<uint8_t> extra(keep.size());
    for(int step=0;step<=intervals;step+=3)
    for(float y:{-.032f,-.016f,0.f,.014f,.026f})for(float z:{.074f,.106f,.13f}){
        const vec3 probeCenter{0,y,z};
        float distance[6]{1,1,1,1,1,1};
        for(size_t i=0;i<candidates.size();++i){
            const auto v=sweep[i].point[step]-probeCenter;
            const auto d=glm::dot(v,v);
            const int id=digits[i]+1;
            distance[id]=std::min(distance[id],d);
        }
        for(auto& d:distance){const float r=std::sqrt(d)+.00075f;d=r*r;}
        for(size_t i=0;i<candidates.size();++i)if(!keep[i]){
            const auto v=sweep[i].point[step]-probeCenter;
            if(glm::dot(v,v)<=distance[digits[i]+1])extra[i]=1;
        }
    }
    for(size_t i=0;i<extra.size();++i)if(extra[i]&&
        std::ranges::find(supports,candidates[i])==supports.end())graspSupports.push_back(candidates[i]);
    if(std::ranges::any_of(pads,[](const auto& pad){return pad.empty();}))heel.clear();
}

FingerControls ContactHand::wrap(vec3 center,vec3 inward,float radius) const {
    // At a fixed tangential offset, compute the shallowest center that
    // clears the heel. Distal phalanges can then close independently.
    if(inward.z<.6f)inward=forward;
    float distance=-.20f;
    for(auto v:heel) {
        const auto d=center-v;
        auto lateral=d-inward*glm::dot(d,inward);
        float rr=radius*radius-glm::dot(lateral,lateral);
        if(rr>0)distance=std::max(distance,std::sqrt(rr)-glm::dot(d,inward));
    }
    if(distance>-.20f)center+=distance*inward;
    FingerControls result{};
    for(int i=0;i<5;++i) {
        auto gap=[&](int step) {
            float dist=10;
            for(const auto& point:pads[i]) {
                auto v=point.point[step]-center;
                dist=std::min(dist,glm::dot(v,v));
            }
            return std::sqrt(dist)-radius;
        };
        int low=0,high=intervals;
        while(high-low>1) {
            const int mid=(high+low)/2;
            if(gap(mid)>0)low=mid;else high=mid;
        }
        const float open=gap(low),closed=gap(high);
        const float u=std::clamp(open/std::max(.00001f,open-closed),0.f,1.f);
        result[i]=std::clamp((low+u)/intervals,0.f,.92f);
    }
    return result;
}
void ContactHand::separateForearm(const Character& actor){
    // A spatial palm grid can include the cuff and nearby folded arm.
    // Their contact normal cannot serve as the palm's normal constraint.
    const auto n=actor.vertices().size();
    std::vector<uint8_t> hand(n),sleeve(n);
    const auto triangles=actor.handTriangles(false);
    for(auto f:triangles)hand[f.x]=hand[f.y]=hand[f.z]=1;
    for(auto f:actor.sectionTriangles(LimbSection::Forearm,false))sleeve[f.x]=sleeve[f.y]=sleeve[f.z]=1;
    std::erase_if(graspSupports,[&](uint32_t i){return !hand[i];});
    for(auto i:supports)if(hand[i])graspSupports.push_back(i);
    if(graspSupports.empty()){graspSupports=supports;return;}
    std::vector<uint32_t> slots(n,~0u);
    // A controller can present the side or back of a hand to the object.
    // Keep those rows after the reduced pad set. Their adjacency is cold
    // unless the user owns the hand orientation.
    auto include=[&](uint32_t index){
        if(slots[index]!=~0u)return;
        slots[index]=uint32_t(corners.size());
        corners.push_back({index,0,0});
    };
    for(auto i:graspSupports)include(i);
    const auto reduced=corners.size();
    for(auto f:triangles)for(int k=0;k<3;++k){
        include(f[k]);
        ++corners[slots[f[k]]].count;
    }
    graspSupports.resize(reduced);
    for(size_t j=0;j<reduced;++j)graspSupports[j]=corners[j].vertex;
    uint32_t count=0;
    for(auto& row:corners){row.first=count;count+=row.count;row.count=0;}
    neighbors.resize(count);
    for(auto f:triangles)for(int k=0;k<3;++k){
        auto& row=corners[slots[f[k]]];
        neighbors[row.first+row.count++]={f[(k+1)%3],f[(k+2)%3]};
    }
    prepareBlocks(actor);
    const auto wrist=actor.rightWrist(),ray=actor.rightElbow()-wrist;
    const float length=glm::length(ray);
    if(length<.001f)return;
    const auto axis=ray/length;
    const auto x=normal(glm::cross(axis,std::abs(axis.y)>.95f?forward:up),up);
    const auto y=glm::cross(axis,x);
    // Compress the sleeve into a set of radial supports. Keep references
    // to real vertices, so morphs and corrected clothing weights still apply.
    constexpr int rings=14,sectors=16;
    std::array<uint32_t,rings*sectors> samples{};
    std::array<float,rings*sectors> radii{};
    for(uint32_t i=0;i<n;++i)if(sleeve[i]&&!hand[i]){
        const auto v=actor.surfacePoint(i)-wrist;
        const int ring=std::clamp(int(glm::dot(v,axis)/length*rings),0,rings-1);
        const float a=glm::dot(v,x),b=glm::dot(v,y),r=a*a+b*b;
        const int sector=std::clamp(int((std::atan2(b,a)/glm::two_pi<float>()+.5f)*sectors),0,sectors-1);
        const auto slot=ring*sectors+sector;
        if(r>radii[slot]){radii[slot]=r;samples[slot]=i;}
    }
    for(int i=0;i<rings*sectors;++i)if(radii[i]>0)sleeveSupports.push_back(samples[i]);
}
// The regular grip query visits a short prefix. Build rejection bounds
// only over the extra rows needed for controlled and rolling hand poses.
void ContactHand::prepareBlocks(const Character& actor){
    const auto& vertices=actor.vertices();
    const size_t reduced=graspSupports.size();
    if(corners.size()<=reduced+128)return;
    constexpr uint32_t width=48;
    blocks.reserve((corners.size()-reduced+width-1)/width);
    for(auto first=uint32_t(reduced);first<corners.size();first+=width){
        const auto last=std::min(first+width,uint32_t(corners.size()));
        const auto begin=uint32_t(bounds.size());
        for(uint32_t i=first;i<last;++i){
            const auto& v=vertices[corners[i].vertex];
            for(int j=0;j<4;++j)if(v.weights[j]>0){
                uint32_t k=begin;
                while(k<bounds.size()&&bounds[k].joint!=v.joints[j])++k;
                const vec3 p(v.position);
                if(k==bounds.size())bounds.push_back({v.joints[j],p,p});
                else{
                    auto& b=bounds[k];
                    b.midpoint=glm::min(b.midpoint,p);
                    b.extent=glm::max(b.extent,p);
                }
            }
        }
        // Scattered blocks can cost more to bound than to skin directly.
        if(bounds.size()-begin>(last-first)/2)bounds.resize(begin);
        // Store minimum and maximum during the fit. Convert once on load.
        for(size_t k=begin;k<bounds.size();++k){
            auto& b=bounds[k];
            const vec3 low=b.midpoint,high=b.extent;
            b.midpoint=(low+high)*.5f;
            b.extent=(high-low)*.5f+.000002f*glm::max(glm::abs(high),glm::abs(low));
        }
        blocks.push_back({first,last,begin,uint32_t(bounds.size())});
    }
    bounds.shrink_to_fit();
}

bool ContactHand::overlaps(const SupportBlock& group,const glm::mat4* palette,vec3 center,float shell)const{
    // A skinned point is a convex combination of its transformed sources.
    // Reject a block only when one plane separates the sphere from every
    // contributing joint box, including those with shear or nonuniform scale.
    if(group.begin==group.end)return true;
    vec3 axis{};
    float edge=0;
    for(auto i=group.begin;i<group.end;++i){
        const auto& b=bounds[i];
        const auto& m=palette[b.joint];
        const auto mid=vec3(m*vec4(b.midpoint,1))-center;
        if(i==group.begin){
            axis=mid;
            edge=glm::length(axis)*shell;
        }
        const auto local=axis*glm::mat3(m);
        if(!(glm::dot(mid,axis)-glm::dot(glm::abs(local),b.extent)>edge))return true;
    }
    return false;
}

void ContactHand::fitSurface(Character& actor,const Animation& clips,CharacterPose& p,
                             vec3 center,float radius,bool held,bool directed) const{
    // A convex prop may cut through a triangle whose corners all clear it.
    // Inspect only incident faces of vertices close to the shell. Work on
    // actual contact points, including a finger below the sphere's equator.
    const auto& vertices=actor.vertices();
    const float scale=p.height/1.72f;
    const float shell=radius+.002f*scale;
    if(corners.empty())return;
    const size_t count=directed&&blocks.empty()?corners.size():graspSupports.size();
    for(int pass=0;pass<(directed?7:2);++pass){
        const auto* palette=actor.skinMatrices().data();
        auto sample=[&](uint32_t index){return skin(vertices[index],palette)-center;};
        float best=shell*shell;
        vec3 witness{};
        bool found=false;
        auto test=[&](vec3 q){
            float rr=glm::dot(q,q);
            if(rr<best){best=rr;witness=q;found=true;}
        };
        auto visit=[&](size_t first,size_t last){
            for(size_t j=first;j<last;++j){
                const auto row=corners[j];
                auto a=sample(row.vertex);
                if(glm::dot(a,a)>shell*shell)continue;
                test(a);
                for(uint32_t k=row.first;k<row.first+row.count;++k){
                    auto pair=neighbors[k];
                    const vec3 b=sample(pair.x),c=sample(pair.y);
                    // Every point on this triangle projects onto 'a' at least
                    // as far as the nearest corner in that direction.
                    const float aa=glm::dot(a,a);
                    const float projection=std::min(aa,std::min(glm::dot(a,b),glm::dot(a,c)));
                    if(projection>0&&projection*projection>=aa*best)continue;
                    test(closestPoint(a,b,c));
                }
            }
        };
        visit(0,count);
        if(directed&&!blocks.empty()){
            const float guard=shell+.00004f*scale+glm::length(center)*.000002f;
            for(const auto& block:blocks){
                if(overlaps(block,palette,center,guard))visit(block.first,block.last);
#ifndef NDEBUG
                else for(uint32_t i=block.first;i<block.last;++i){
                    const auto q=sample(corners[i].vertex);
                    assert(glm::dot(q,q)>shell*shell);
                }
#endif
            }
        }
        if(!found)return;
        const float length=std::sqrt(best),gap=length-radius;
        if(length<1.e-7f)return;
        if(gap>.000008f*scale&&(!held||gap<.00018f*scale))return;
        const float delta=std::clamp(.000035f*scale-gap,-.0015f*scale,.0015f*scale);
        p.rightTarget+=witness*(delta*p.rightWeight/length);
        clips.update(actor,p);
    }
}
void ContactHand::clearSleeve(Character& actor,const Animation& clips,CharacterPose& p,
                              vec3 center,float radius,float amount,float freedom) const{
    if(sleeveSupports.empty()||amount<=0)return;
    const float scale=p.height/1.72f;
    const float clear=.0055f*scale,width=.009f*scale;
    auto closest=[&](vec3& witness){
        float best=1.e8f;
        for(auto i:sleeveSupports){
            const auto q=actor.surfacePoint(i),d=q-center;
            const float rr=glm::dot(d,d);
            if(rr<best){best=rr;witness=q;}
        }
        return std::sqrt(best)-radius;
    };
    vec3 point{};
    float gap=closest(point);
    if(gap>=clear+width)return;
    if(freedom>0){
        // Once the sphere is free, use a share of the available motion
        // at the palm. This reduces the elbow speed for a transverse release.
        const auto wrist=actor.rightWrist(),axis=actor.rightElbow()-wrist;
        const float t=std::clamp(glm::dot(center-wrist,axis)/std::max(1.e-8f,glm::dot(axis,axis)),0.f,1.f);
        const auto direction=normal(wrist+t*axis-center,normal(point-center,up));
        const float slope=std::max(0.f,width-std::abs(clear-gap));
        const float length=std::min(freedom,.85f*(std::max(0.f,clear-gap)+slope*slope/(4*width)));
        const auto old=p.rightTarget;
        p.rightTarget+=direction*length;
        clips.update(actor,p);
        const float current=closest(point);
        if(current>gap)gap=current;
        else{p.rightTarget=old;clips.update(actor,p);gap=closest(point);}
        if(gap>=clear+width)return;
    }
    const float initial=p.rightElbowOffset;
    const auto wrist=actor.rightWrist();
    const auto axis=normal(wrist-actor.rightShoulder(),forward);
    const auto radial=normal(point-center,up);
    const float grad=glm::dot(radial,glm::cross(axis,point-wrist));
    float sign=grad>0?1.f:-1.f;
    auto offset=[&](float angle){
        p.rightElbowOffset=initial+angle;
        clips.update(actor,p);
        return closest(point);
    };
    // Shoulder, wrist limits and the sleeve can all move during the IK
    // solve. Probe the actual response before following the estimated slope.
    constexpr float probe=.07f;
    float plus=offset(sign*probe);
    if(plus<=gap){
        const float minus=offset(-sign*probe);
        if(minus>plus){sign=-sign;plus=minus;}
    }
    if(plus<=gap){offset(0);return;}
    // Start the deflection before first contact to keep the opening and
    // closing of the contact interval differentiable.
    const float blend=std::max(0.f,width-std::abs(clear-gap));
    const float goal=glm::mix(gap,std::max(gap,clear)+blend*blend/(4*width),amount);
    float slope=std::max(.02f*scale,(plus-gap)/probe);
    constexpr float limit=.80f;
    float angle=std::min(limit,(goal-gap)/slope);
    float now=offset(sign*angle);
    if(now<gap){offset(0);return;}
    float low=0,high=limit;
    for(int iteration=0;iteration<4&&std::abs(goal-now)>.0004f*scale;++iteration){
        if(now<goal)low=angle;else high=angle;
        slope=std::max(.02f*scale,(now-gap)/std::max(.001f,angle));
        float next=angle+(goal-now)/slope;
        if(high-low<.001f)break;
        if(next<=low||next>=high)next=high==limit&&now<goal?limit:(low+high)*.5f;
        const float test=offset(sign*next);
        if(next>angle&&test<=now){offset(sign*angle);return;}
        angle=next;now=test;
    }
}
void ContactHand::calibrate(Character& actor,const PhysicsConfig& cfg){
    curl=.5f;along=.021f;sphereOffset=.022f;
    heel.clear();for(auto& p:pads)p.clear();for(auto& rows:padRows)rows.clear();
    supports.clear();graspSupports.clear();sleeveSupports.clear();corners.clear();neighbors.clear();
    blocks.clear();bounds.clear();
    handVertices.clear();reset();if(!actor.rightArmAvailable())return;
    CharacterPose p;
    p.rightWeight=1;
    p.rightTarget={-.32f,1.27f,.34f};
    p.rightRotation=glm::angleAxis(glm::half_pi<float>(),vec3(1,0,0));
    p.rightRotationWeight=1;
    // Build the two support faces of a coarse palm-space grid. Keep actual
    // vertex weights so the support follows individual finger articulation.
    struct Cell {float lo=1,hi=-1;uint32_t a{},b{};};
    std::array<Cell,24*36> grid{};
    actor.update(p);
    const auto inv=glm::conjugate(actor.rightPalmRotation());
    const auto center=actor.rightHand();auto matrices=actor.skinMatrices().data();
    auto& vertices=actor.vertices();
    handVertices.resize(vertices.size());
    for(uint32_t i=0;i<vertices.size();++i){
        vec3 q=inv*(skin(vertices[i],matrices)-center);
        if(std::abs(q.z)>.137f)continue;
        int x=int(std::floor(q.x*100))+12,y=int(std::floor(q.y*100))+20;
        if(x<0||x>=24||y<0||y>=36)continue;
        handVertices[i]=true;
        auto& cell=grid[24*y+x];
        if(q.z<cell.lo){cell.lo=q.z;cell.a=i;}
        if(q.z>cell.hi){cell.hi=q.z;cell.b=i;}
    }
    for(auto& c:grid)if(c.lo<=c.hi){
        supports.push_back(c.a);if(c.a!=c.b)supports.push_back(c.b);
    }
    // Fit a circular cross section between the palm and the distal phalanges.
    // A single nearest vertex allows a hanging sphere to touch only a nail.
    // Score multiple contact regions on the imported skin instead.
    float best=1.e7f;
    std::vector<vec3> samples;
    float radius=cfg.propRadius;
    if(cfg.enableProp)for(int k=0;k<=15;++k){
        float amount=.20f+.05f*k;
        p.rightGrip=amount;actor.update(p);
        matrices=actor.skinMatrices().data();
        samples.clear();
        for(auto i:supports){
            auto q=inv*(skin(vertices[i],matrices)-center);
            if(q.y>=-.047f&&q.z>-.04f)samples.push_back(q);
        }
        for(int j=-4;j<=25;++j){
            const float depth=j*.002f;
            float z=radius-.04f;
            for(auto q:samples){
                float dist=radius*radius-q.x*q.x-(q.y-depth)*(q.y-depth);
                if(dist>0)z=std::max(z,q.z+std::sqrt(dist));
            }
            float baseGap=.12f,middle=.12f,end=.12f;
            vec3 contact{0,depth,z};
            for(auto q:samples){
                float gap=glm::distance(q,contact)-radius;
                if(q.y<.024f&&std::abs(q.x)<.021f)baseGap=std::min(baseGap,gap);
                if(q.y>.025f&&q.y<=.061f&&std::abs(q.x)<.035f)middle=std::min(middle,gap);
                if(q.y>.065f&&std::abs(q.x)<.035f)end=std::min(end,gap);
            }
            float score=baseGap*1.35f+middle+end*1.5f+.15f*std::abs(depth-.024f)+
                        .017f*(1-amount)+.12f*std::abs(z-radius-.018f);
            if(score<best){best=score;curl=amount;along=depth;sphereOffset=z-radius;}
        }
    }
    p.rightGrip=0;actor.update(p);
    fitPads(actor,p);
    if(!heel.empty()) {
        along=std::clamp(along,std::min(.024f,.38f*radius),std::min(.036f,.43f*radius));
        float z=radius;
        for(auto q:heel) {
            float rr=radius*radius-q.x*q.x-(q.y-along)*(q.y-along);
            if(rr>0)z=std::max(z,q.z+std::sqrt(rr));
        }
        sphereOffset=z-radius;
    }
    separateForearm(actor);
    std::printf("palm_samples=%zu curl=%.3f depth=%.3f\n",supports.size(),curl,along);
    actor.update({});
}
void ContactHand::preparePressure(PressureProbe& out,const Character& source,const PhysicsConfig& scene){
    PressureProbe next;
    if(!scene.enableHand||!scene.enableProp||!source.rightArmAvailable()||scene.propRadius<.015f){
        out=std::move(next);return;
    }
    // Train on an instance. Neither the published pose nor the live
    // fixed-step grip and release memory participate in this cold path.
    next.bind(source,false,scene.propRadius);
    auto actor=source.instance();
    Evaluation eval;
    auto& cfg=eval.scene.physics;
    cfg.propRadius=scene.propRadius;cfg.handRadius=scene.handRadius;
    cfg.enableTable=cfg.enablePad=false;
    cfg.fixedDt=1.f/120.f;
    const auto shoulder=actor.rightShoulder();
    const float reach=glm::distance(shoulder,actor.rightElbow())+
        glm::distance(actor.rightElbow(),actor.rightWrist())+glm::distance(actor.rightWrist(),actor.rightHand());
    ContactHand solver;
    solver.calibrate(actor,cfg);
    Animation clips;
    PhysicsState state{};
    state.grabbed=true;state.grabbedId=propBody;
    constexpr std::array<vec3,3> rays{{{-.30f,-.38f,.68f},{-.04f,-.13f,.76f},{-.15f,-.27f,.56f}}};
    constexpr std::array<vec3,3> normals{{{0,1,0},{.09f,1,-.12f},{-.09f,1,.12f}}};
    for(auto ray:rays)for(auto normal:normals)for(int ticks:{4,8,14}){
        const auto center=shoulder+ray*reach;
        state.prop.position=center;
        state.hand.position=center+glm::normalize(normal)*(cfg.propRadius+cfg.handRadius+.002f);
        solver.reset();
        for(int i=0;i<ticks;++i)solver.advance(state,cfg,nullptr);
        auto& p=eval.pose;
        p={};p.time=.5f;p.rightTarget=state.hand.position;p.rightWeight=1;
        p.rightElbowTarget=shoulder+vec3(-.54f,-.57f,.01f)*reach;
        p.rightElbowWeight=.48f;
        solver.solve(actor,clips,eval,state,nullptr,true);
        next.observe(actor,center);
    }
    next.seal();
    out=std::move(next);
}

PressureResult ContactHand::pressure(const Character& actor,PressureProbe& probe,const PhysicsState& state,
                                     const PhysicsConfig& cfg,bool directed,float strength,float preload)const{
    if(!probe.ready()||!cfg.enableHand||!cfg.enableProp||state.output!=PhysicsOutput::Interactive||
       !state.grabbed||state.grabbedId!=propBody||memory.grasp<=0||strength==0||preload==0)return {};
    if(!(strength>0&&strength<=1))throw std::invalid_argument("Invalid contact pressure strength");
    PressureInput request{state.prop.position,cfg.propRadius,strength*glm::smoothstep(0.f,1.f,memory.grasp),preload};
    request.directed=directed;
    return probe.sample(actor,request);
}
void ContactMemory::advance(const PhysicsState& s,const PhysicsConfig& cfg,const Physics* physics){
    const float step=cfg.fixedDt;
    grasp=std::clamp(grasp+(s.grabbed?step/.092f:-step/.138f),0.f,1.f);
    if(!s.grabbed){
        linger=std::max(0.f,linger-step/.202f);
        if(!linger)anchorId=noBody;
        return;
    }
    Surface held;
    if(s.grabbedId==propBody){
        held.center=s.prop.position;held.radius=cfg.propRadius;
    }else{
        if(!physics)return;
        auto found=std::ranges::find(cfg.bodies,s.grabbedId,&SceneBody::id);
        if(found==cfg.bodies.end())return;
        auto b=physics->bodyState(found->id);if(!b)return;
        auto q=b->rotation;
        held={b->position,found->halfExtents,quat(q.w,q.x,q.y,q.z),found->shape==BodyShape::Sphere?found->radius:0};
    }
    separation=held.gap(s.hand.position,anchorNormal);
    sphereAnchor=held.radius>0;anchorId=s.grabbedId;
    linger=1;
}
void ContactHand::solve(Character& actor,const Animation& clips,Evaluation& eval,
                        const PhysicsState& state,const PhysicsSample* sample,bool orient,
                        const PhysicsBracket* interval,uint32_t* reads){
    const auto& cfg=eval.scene.physics;
    auto& p=eval.pose;
    if(!cfg.enableHand||p.rightWeight<=0||supports.empty()){
        clips.update(actor,p);return;
    }
    vec3 proxy=state.hand.position;
    Surface touched{};
    vec3 surfaceNormal=up;
    float distance=1.e6f;
    bool isGrip=false;
    uint32_t closest=noBody;
    auto consider=[&](Surface shape,bool held,uint32_t id=noBody){
        if(isGrip||(!held&&state.grabbed))return;
        vec3 n;
        float gap=shape.gap(proxy,n);
        if(gap<distance||held){touched=shape;closest=id;distance=gap;surfaceNormal=n;isGrip=held;}
    };
    if(cfg.enableProp)consider({.center=state.prop.position,.radius=cfg.propRadius},state.grabbedId==propBody,propBody);
    if(cfg.enableTable)consider({.center={cfg.tableCenter.x,cfg.tableTop-tableHalfThickness,cfg.tableCenter.y},
        .extent={cfg.tableHalfExtent.x,tableHalfThickness,cfg.tableHalfExtent.y}},false);
    if(cfg.enablePad)consider({.center={cfg.padCenter.x,cfg.tableTop+.021f,cfg.padCenter.y},
        .extent={.120f,.022f,.100f}},false);
    for(auto& b:cfg.bodies){
        bool grabbed=state.grabbedId==b.id;
        if(!grabbed&&state.grabbed)continue;
        vec3 pos=b.position;
        vec4 q=b.rotation;
        if(b.mass>0){
            if(!sample)continue;
            const bool blend=interval&&interval->match==PhysicsMatch::Between;
            const auto solved=blend?interval->bodyPose(b.id):sample->bodyPose(b.id);
            if(!solved)throw std::runtime_error("Missing published contact surface");
            if(reads)*reads+=blend?2u:1u;
            pos=solved->position;q=solved->rotation;
        }
        consider({pos,b.halfExtents,quat(q.w,q.x,q.y,q.z),b.shape==BodyShape::Sphere?b.radius:0},grabbed,b.id);
    }
    const float handScale=p.height/1.72f;
    const float closure=glm::smoothstep(0.f,1.f,memory.grasp);
    if(!eval.rightCurl)p.rightGrip=glm::mix(.06f,curl,closure);
    float clearance=std::max(0.f,distance-cfg.handRadius);
    const float proximity=isGrip?1.f:1.f-glm::smoothstep(.012f,.135f,clearance);
    const float released=isGrip?0.f:glm::smoothstep(0.f,1.f,memory.linger)*
        (closest==memory.anchorId?1.f:glm::smoothstep(.004f,.075f,clearance));
    const float falloff=std::max(proximity,released);
    const auto arm=glm::angleAxis(p.yaw,up);
    bool over=cfg.enableTable&&std::abs(proxy.x-cfg.tableCenter.x)<cfg.tableHalfExtent.x+.05f
           &&std::abs(proxy.z-cfg.tableCenter.y)<cfg.tableHalfExtent.y+.05f;
    float support=over?(1-glm::smoothstep(.10f,.29f,proxy.y-cfg.tableTop)):0;
    if(support>0&&p.rightElbowWeight<=0){
        p.rightElbowTarget=p.feet+arm*vec3(-.82f*handScale,0,-.04f);
        p.rightElbowTarget.y=cfg.tableTop+.14f*handScale;
        p.rightElbowWeight=support*p.rightWeight;
    }
    if(falloff<.0001f){clips.update(actor,p);if(touched.radius>0)clearSleeve(actor,clips,p,touched.center,touched.radius,p.rightWeight);return;}
    if(!isGrip&&over&&surfaceNormal.y<.90f) {
        surfaceNormal=normal(glm::mix(surfaceNormal,up,support),up);
    }
    if(released>0){
        // A fast sideways departure must not twist the wrist around the
        // escaping object. Retain orientation until the fingers have opened.
        const float blendAnchor=closest==memory.anchorId?std::min(1.f,memory.linger*2):released;
        surfaceNormal=normal(glm::mix(surfaceNormal,memory.anchorNormal,blendAnchor),memory.anchorNormal);
    }
    vec3 reaching=proxy-p.feet-arm*vec3(-.20f*handScale,0,0);
    reaching.y=0;
    vec3 aim=arm*forward*.32f+reaching;
    vec3 tangent=aim-surfaceNormal*glm::dot(aim,surfaceNormal);
    if(glm::dot(tangent,tangent)<.001f)tangent=glm::cross(arm*vec3(1,0,0),surfaceNormal);
    tangent=normal(tangent,up);
    const auto side=normal(glm::cross(tangent,-surfaceNormal),arm*vec3(1,0,0));
    float weight=falloff*p.rightWeight;
    orient=orient&&!eval.rightOrient&&p.rightRotationWeight<=0;
    if(orient){
        p.rightRotation=glm::normalize(glm::quat_cast(glm::mat3(side,tangent,-surfaceNormal)));
        p.rightRotationWeight=weight;
    }
    // A rigid proxy represents the whole palm. The IK anchor lives inside
    // the skin, at a different distance from the contact plane.
    float wanted=isGrip?0.f:clearance;
    float offset=handScale*.022f;
    vec3 anchor=proxy+surfaceNormal*(wanted+offset-distance);
    if(touched.radius>0)anchor-=tangent*(along*handScale);
    if(released>0){
        auto last=proxy+memory.anchorNormal*((memory.sphereAnchor?sphereOffset*handScale:offset)-memory.separation);
        if(memory.sphereAnchor)last-=tangent*(along*handScale);
        anchor=glm::mix(anchor,last,released);
    }
    p.rightTarget=glm::mix(proxy,anchor,falloff);
    clips.update(actor,p);
    const bool separate=touched.radius>0&&!sleeveSupports.empty();
    if(separate){
        auto center=touched.center;
        float freedom=0;
        if(released>0&&memory.sphereAnchor&&closest==memory.anchorId){
            const auto held=proxy-memory.anchorNormal*(touched.radius+memory.separation);
            const auto travel=center-held;
            const auto direction=normal(actor.rightElbow()-held,-forward);
            const float unloading=released*glm::smoothstep(0.f,.55f,-glm::dot(normal(travel,up),direction));
            center=glm::mix(center,held,unloading);
            freedom=released*(1-unloading)*std::min(.031f*handScale,glm::length(travel));
        }
        clearSleeve(actor,clips,p,center,touched.radius,p.rightWeight,freedom);
    }
    if(weight<.08f)return;
    // Author-owned rotations, curl and named finger tracks take priority.
    // Release still uses the fixed-step contact normal and separation.
    // Reconstruct the last sphere relative to the hand while it rolls away.
    const bool automatic=orient&&!eval.rightCurl&&!heel.empty()&&
                         p.rightThumb.weight==0&&touched.radius>0&&weight>.08f;
    bool refine=false;
    std::array<bool,5> driven{};
    float thumbAmount=0;
    if(automatic) {
        vec3 object=touched.center;
        float thumbRelease=1,digitRelease=1;
        if(released>0&&memory.sphereAnchor&&closest==memory.anchorId) {
            const vec3 held=proxy-memory.anchorNormal*(touched.radius+memory.separation);
            const auto travel=glm::conjugate(actor.rightPalmRotation())*(object-held)/touched.radius;
            // Stop following the proxy clearance as the ball passes the
            // thumb. Retain it toward the cuff to keep the sleeve clear.
            const float sideExit=travel.x+std::min(0.f,travel.y);
            wanted*=1-released*glm::smoothstep(.025f,.45f,sideExit);
            // Ease the palm back toward its physical height before the
            // last contact disappears. This prevents a second downward dip.
            const float height=std::max(0.f,glm::dot(proxy-p.rightTarget,memory.anchorNormal));
            const float reach=std::clamp(sideExit/1.45f,0.f,1.f);
            p.rightTarget+=memory.anchorNormal*(.58f*height*reach*(2-reach));
            // Only accelerate the pads facing the escape direction.
            thumbRelease=1-.66f*glm::smoothstep(.015f,.78f,travel.x);
            digitRelease=1-.38f*glm::smoothstep(.08f,.76f,std::max(travel.y,std::abs(travel.x)));
            object=held;
        }
        auto local=glm::conjugate(actor.rightPalmRotation())*(object-actor.rightHand())/handScale;
        float envelope=1-glm::smoothstep(.016f,.060f,std::abs(local.x));
        envelope*=1-glm::smoothstep(.035f,.095f,std::abs(local.y-along));
        const auto fit=wrap(local,glm::conjugate(actor.rightPalmRotation())*(-surfaceNormal),touched.radius/handScale);
        // Prepare the hand before contact and avoid closing the little finger
        // as early as the index finger. On release, let the palm clear first.
        const float reach=std::max(proximity*(1-released),closure);
        const float close=digitRelease*closure;
        const float approach=digitRelease*reach;
        const float shaped=envelope*weight;
        for(int i=1;i<5;++i)if(p.rightFingers[i]<0&&!clips.hasFingerTrack(false,i)) {
            driven[i]=true;
            float rest=glm::mix(.06f,fit[i]*(.35f+.035f*i),approach);
            float amount=glm::mix(rest,fit[i],close);
            p.rightFingers[i]=glm::mix(p.rightGrip,amount,shaped);
        }
        if(p.rightFingers[0]<0&&!clips.hasFingerTrack(false,0)) {
            float initial=std::max(0.f,fit[0]-.32f);
            const float turnIn=thumbRelease*closure,pre=thumbRelease*reach;
            float turn=glm::mix(initial,fit[0],turnIn);
            driven[0]=true;thumbAmount=turn;
            // Abduct the thumb as the ball rolls across it. Opening every
            // digit at once would put most of the impulse into the wrist.
            const auto spread=glm::angleAxis(.89f*(1-thumbRelease),up);
            p.rightThumb={spread*opposition(turn),shaped*glm::mix(pre*.82f,1.f,turnIn),
                          tipAngle*glm::mix(.32f*pre,1.f,turnIn)};
        }
        refine=isGrip&&closure>.99f&&shaped>.99f;
        clips.update(actor,p);
    }

    const auto& vertices=actor.vertices();
    const int maxIterations=refine?7:released>0?6:4;
    for(int iteration=0;iteration<maxIterations;++iteration){
        float minGap=1.e6f,planeGap=1.e6f;
        vec3 outward=surfaceNormal;
        const auto* palette=actor.skinMatrices().data();
        for(auto index:separate?graspSupports:supports){
            vec3 n;
            auto point=skin(vertices[index],palette);
            if(over&&std::abs(point.x-cfg.tableCenter.x)<cfg.tableHalfExtent.x&&
               std::abs(point.z-cfg.tableCenter.y)<cfg.tableHalfExtent.y)
                planeGap=std::min(planeGap,point.y-cfg.tableTop);
            float gap=touched.gap(point,n);
            if(gap<minGap){minGap=gap;outward=n;}
        }
        if(planeGap<-.0003f&&weight>=.75f){
            p.rightTarget.y+=std::min(.033f,-planeGap);
            clips.update(actor,p);continue;
        }
        // Enforce non-penetration at all distances. Fade *attraction* to
        // a proxy clearance so that the final correction is continuous.
        float match=isGrip?1.f:(1-glm::smoothstep(.001f,.055f,clearance))*(1-released);
        float delta=std::max(-minGap,(wanted-minGap)*match);
        if(refine&&iteration+1<maxIterations&&std::abs(delta)<.00015f) {
            // Shared skin weights make the independent support sweeps an
            // approximation. Correct any residual on the measured pads once.
            refine=false;
            for(int i=0;i<5;++i)if(driven[i]) {
                float gap=1;
                for(auto id:padRows[i])gap=std::min(gap,glm::distance(touched.center,skin(vertices[id],palette))-touched.radius);
                float slope=i==0?.057f:i==4?.085f:i==3?.078f:.119f;
                float adjustment=std::clamp((gap-.00012f)/(slope*handScale),0.f,.042f);
                if(i==0)p.rightThumb.rotation=opposition(std::min(.98f,thumbAmount+adjustment));
                else p.rightFingers[i]=std::min(.98f,p.rightFingers[i]+adjustment);
            }
            clips.update(actor,p);continue;
        }
        if(std::abs(delta)<(isGrip?.000045f:.00018f))break;
        // At the edge of a sphere, pulling tangentially would twist the arm.
        // Keep corrections normal to the surface at the proxy.
        float proj=glm::dot(outward,surfaceNormal);
        if(!isGrip&&(proj<.25f||(released>0&&delta>0))){
            if(delta<=0)break;
            auto correction=outward;
            if(released>0&&memory.sphereAnchor&&proj>.05f){
                // Keep some of the fixed-step normal as the contact moves
                // onto the thumb. Preserve the exact outward projection.
                const auto bias=surfaceNormal*(.7f*released);
                correction=(outward+bias)/(1+glm::dot(outward,bias));
            }
            p.rightTarget+=correction*std::min(.025f,delta)*weight;
        }else{
            float d=std::clamp(delta/std::max(.43f,proj),-.018f,.025f);
            p.rightTarget+=surfaceNormal*d*weight;
        }
        clips.update(actor,p);
    }
    // A rolling object can catch a side of the hand not sampled by a
    // palm-facing grip. Cover the whole hand briefly while releasing it.
    if(touched.radius>0)fitSurface(actor,clips,p,touched.center,touched.radius,isGrip,!orient||released>0);
    // Adjacent constraints can meet at the same contact. If a sphere rolls
    // past a supporting surface, project out of both even after the primary
    // surface changes. Never move the simulated body to match a visual pose.
    if(!state.grabbed&&cfg.enableProp&&over&&
       glm::distance(proxy,state.prop.position)<cfg.propRadius+.18f){
        for(int pass=0;pass<5;++pass){
            float table=0,ball=0;vec3 out{};
            const auto* palette=actor.skinMatrices().data();
            for(auto i:supports){
                vec3 q=skin(vertices[i],palette);
                if(std::abs(q.x-cfg.tableCenter.x)<cfg.tableHalfExtent.x&&
                   std::abs(q.z-cfg.tableCenter.y)<cfg.tableHalfExtent.y)
                    table=std::max(table,cfg.tableTop-q.y);
                vec3 d=q-state.prop.position;
                float radius=glm::length(d),depth=cfg.propRadius-radius;
                if(depth>ball){ball=depth;out=normal(d,up);}
            }
            if(std::max(table,ball)<.00012f)break;
            vec3 bias=out*ball;
            bias.y=std::max(bias.y,table);
            p.rightTarget+=bias*p.rightWeight;
            clips.update(actor,p);
        }
    }
}
} // namespace studio
