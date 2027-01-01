#include "Internal.hpp"
#include <functional>
#include <map>
#include <queue>

namespace studio {
using namespace rig;
namespace {
constexpr int levels=16;

// Four occupied influences leave no room for a weight split. Try all
// subsets of shared bend slots, with a fractional alias only where the
// closest subset misses by more than 3.5% of the bend.
std::array<int,4> selectBends(vec4 weights,std::span<const int> active,float wanted){
    int choice=0;
    float error=wanted;
    const int count=int(active.size());
    for(int bits=1;bits<(1<<count);++bits){
        float amount=0;
        for(int k=0;k<count;++k)if(bits&(1<<k))amount+=weights[active[k]];
        if(std::abs(wanted-amount)<std::abs(error)){
            choice=bits;error=wanted-amount;
        }
    }
    std::array<int,4> steps{};
    for(int k=0;k<count;++k)if(choice&(1<<k))steps[active[k]]=levels;
    constexpr float halfStep=.5f/levels;
    if(std::abs(error)>.035f){
        for(int j:active){
            const float step=weights[j]/levels;
            if(step<1.e-8f)continue;
            const float change=std::clamp(std::round(error/step),-float(steps[j]),float(levels-steps[j]));
            if(std::abs(error-change*step)<=halfStep){
                steps[j]+=int(change);
                break;
            }
        }
    }
    return steps;
}

// A scan often stores the thumb, web and index knuckle in the same lateral
// range. Use topology distal to the web to find the thumb. Measure the
// falloff back to the wrist along the surface, never through the air gap.
struct Region {
    std::vector<vec3> points;
    std::vector<std::vector<uint32_t>> edges;
    std::vector<uint32_t> vertex;
    std::map<std::array<int,3>,uint32_t> welded;
    explicit Region(size_t count):vertex(count,UINT32_MAX) {}
    void add(size_t i,vec3 p) {
        auto v=glm::ivec3(glm::round(p*100000.f));
        auto [it,fresh]=welded.try_emplace({v.x,v.y,v.z},uint32_t(points.size()));
        if(fresh){points.push_back(p);edges.emplace_back();}
        vertex[i]=it->second;
    }
    void connect(uint32_t a,uint32_t b) {
        auto i=vertex[a],j=vertex[b];
        if(i==UINT32_MAX||j==UINT32_MAX||i==j)return;
        edges[i].push_back(j);edges[j].push_back(i);
    }
    std::vector<uint32_t> findTip(float cut) const {
        std::vector<bool> used(points.size());
        std::vector<uint32_t> work,best;
        size_t largest=0;
        for(uint32_t i=0;i<points.size();++i) {
            if(used[i]||points[i].y<cut)continue;
            used[i]=true;work.clear();work.push_back(i);
            vec3 center{};float end=0;
            for(size_t k=0;k<work.size();++k) {
                auto node=work[k];
                center+=points[node];end=std::max(end,points[node].y);
                for(auto j:edges[node])if(!used[j]&&points[j].y>=cut) {
                    used[j]=true;work.push_back(j);
                }
            }
            largest=std::max(largest,work.size());
            center/=float(work.size());
            if(work.size()>=20&&center.x>.135f&&center.y>.165f&&end>.235f&&end<.49f
               &&work.size()>best.size())best=work;
        }
        if(largest<2*best.size())best.clear();
        return best;
    }
    std::vector<float> weights() const {
        std::vector<uint32_t> tip;
        bool narrow=false;
        for(float cut:{.114f,.145f,.177f,.215f,.254f,.293f}) {
            narrow=cut>.215f;
            tip=findTip(cut);
            if(!tip.empty())break;
        }
        if(tip.empty())return {};
        std::vector<float> distance(points.size(),1.f);
        using Pair=std::pair<float,uint32_t>;
        std::priority_queue<Pair,std::vector<Pair>,std::greater<Pair>> pending;
        for(auto i:tip)if(points[i].y>.21f){distance[i]=0;pending.emplace(0.f,i);}
        while(!pending.empty()) {
            const auto [d,i]=pending.top();pending.pop();
            if(d>distance[i])continue;
            for(auto j:edges[i]) {
                float cost=d+glm::distance(points[i],points[j]);
                if(cost<.32f&&cost<distance[j]) {
                    distance[j]=cost;
                    pending.emplace(cost,j);
                }
            }
        }
        for(size_t i=0;i<distance.size();++i) {
            auto& d=distance[i];
            d=1-glm::smoothstep(.015f,.32f,d);
            if(narrow) {
                // A scan may bridge the first web almost to the tip. Avoid
                // pulling the index knuckle into a full opposition swing.
                float edge=points[i].x+.52f*points[i].z;
                d*=glm::smoothstep(.045f,.26f,edge)*.5f;
            }
        }
        return distance;
    }
};
}

void CharacterBuilder::prepareOpposition(Arm& arm) {
    if(!options.refineThumbOpposition||!arm.fingers.empty())return;
    const auto& hand=nodes[arm.hand];
    const mat3 basis=mat3(hand.bind);
    const auto axis=unit(basis*arm.center,Y);
    const auto normal=unit(basis*arm.normal,Z);
    const auto thumb=unit(basis*arm.thumb,X);
    const auto origin=position(hand.bind);
    const float length=glm::length(basis*arm.center)/.369f;
    if(length<tolerance||std::abs(glm::determinant(basis))<1.e-16f)return;
    const vec3 pivot=glm::inverse(basis)*((thumb*.15f+axis*.404f+normal*.031f)*length);
    const auto count=extra.size();
    for(size_t h=0;h<count;++h) {
        const auto& joint=extra[h];
        if(joint.side!=arm.side||joint.original!=none||joint.bend.digit!=0)continue;
        const auto sid=joint.bend.parent;
        const auto base=hand.bind*slots[sid].inverseBind;
        const auto thumbSlot=uint32_t(slots.size()+h);
        auto belongs=[&](uint32_t slot) {
            return slot==sid||(slot<=thumbSlot&&slot>=thumbSlot-8);
        };
        Region region(vertices.size());
        for(size_t i=0;i<vertices.size();++i) {
            const auto& v=vertices[i];
            float influence=0;
            for(int k=0;k<4;++k)if(belongs(v.joints[k]))influence+=v.weights[k];
            if(influence<.45f)continue;
            const auto q=(vec3(base*v.position)-origin)/length;
            vec3 p{glm::dot(q,thumb),glm::dot(q,axis)-.369f,glm::dot(q,normal)};
            if(finite(p)&&p.y>-.16f&&glm::dot(p,p)<1.5f)region.add(i,p);
        }
        for(size_t i=0;i<indices.size();i+=3) {
            region.connect(indices[i],indices[i+1]);
            region.connect(indices[i+1],indices[i+2]);
            region.connect(indices[i+2],indices[i]);
        }
        auto weights=region.weights();
        if(weights.empty())continue;
        // Fit the terminal hinge from the isolated thumb patch. The end is
        // measured along the palm, independently from the index projection.
        float end=0;
        for(size_t i=0;i<weights.size();++i)if(weights[i]>.94f)
            end=std::max(end,region.points[i].y);
        const float level=end-.122f;
        vec3 crease{};unsigned samples=0;
        for(size_t i=0;i<weights.size();++i){
            const auto q=region.points[i];
            if(weights[i]>.94f&&std::abs(q.y-level)<.025f){
                crease+=q;++samples;
            }
        }
        const bool distal=samples>=8&&end>.24f&&end<.49f;
        if(distal){
            crease/=float(samples);
            arm.thumbHinge=glm::inverse(basis)*((thumb*crease.x+axis*(level+.369f)+normal*crease.z)*length);
        }
        // A new slot follows its original exactly when opposition is off.
        // Split a single influence when a slot is free. If all four are
        // already occupied, retain them exactly and encode the partial
        // opposition into a shared fractional palette alias.
        std::map<std::array<uint32_t,3>,uint32_t> aliases;
        const auto firstAlias=uint32_t(slots.size()+extra.size());
        auto alias=[&](uint32_t source,int amount=levels,uint32_t flex=0) {
            auto [it,fresh]=aliases.try_emplace(std::array{source,uint32_t(amount),flex},uint32_t(slots.size()+extra.size()));
            if(fresh)extra.push_back({arm.side,Curl{sid,pivot},int(source),float(amount)/levels,float(flex)/levels});
            return it->second;
        };
        for(size_t i=0;i<vertices.size();++i) {
            auto id=region.vertex[i];
            if(id==UINT32_MAX||weights[id]<.0001f)continue;
            auto& v=vertices[i];
            int free=-1;
            uint32_t mask=0;
            for(int k=0;k<4;++k) {
                if(v.weights[k]==0)free=k;
                else if(belongs(v.joints[k]))mask|=1u<<k;
            }
            float remaining=weights[id];
            for(bool first:{true,false})for(int j=0;j<4&&remaining>.00001f;++j) {
                if(!(mask&(1u<<j))||(v.joints[j]==thumbSlot)!=first)continue;
                if(v.weights[j]<=remaining+.00001f) {
                    remaining-=v.weights[j];v.joints[j]=alias(v.joints[j]);
                } else if(free<0) {
                    const int amount=int(std::round(levels*remaining/v.weights[j]));
                    if(amount)v.joints[j]=alias(v.joints[j],amount);
                    remaining=0;
                } else {
                    v.joints[free]=alias(v.joints[j]);
                    v.weights[free]=remaining;v.weights[j]-=remaining;
                    remaining=0;
                }
                mask&=~(1u<<j);
            }
            if(!distal)continue;
            // The bend delta is independent of the source joint. Its
            // coefficient is the sum of the weights on the opposed surface.
            // Split that sum once, preserving every source weight at rest.
            const float turn=glm::smoothstep(level-.06f,level+.06f,region.points[id].y)*
                             glm::smoothstep(.5f,.94f,weights[id]);
            if(turn<=0)continue;
            int slot=-1,n=0;
            std::array<int,4> active{};
            float sum=0;
            for(int j=0;j<4;++j){
                if(v.weights[j]<=0){slot=j;continue;}
                if(v.joints[j]<firstAlias)continue;
                const auto& e=extra[v.joints[j]-slots.size()];
                if(e.influence<1)continue;
                active[n++]=j;
                sum+=v.weights[j];
            }
            auto bend=[&](int j,int amount=levels) {
                const auto source=uint32_t(extra[v.joints[j]-slots.size()].original);
                return alias(source,levels,amount);
            };
            const float wanted=sum*turn;
            if(n==0)continue;
            if(slot>=0){
                float left=wanted;
                for(int k=0;k<n&&left>.000001f;++k){
                    int j=active[k];
                    if(left>=v.weights[j]-.000001f){
                        v.joints[j]=bend(j);
                        left-=v.weights[j];
                    }else{
                        v.joints[slot]=bend(j);
                        v.weights[slot]=left;
                        v.weights[j]-=left;
                        break;
                    }
                }
            }else{
                const auto factors=selectBends(v.weights,std::span(active.data(),n),wanted);
                for(int j=0;j<4;++j)if(factors[j])v.joints[j]=bend(j,factors[j]);
            }
        }
        arm.oppositionSlots+=aliases.size();
    }
}

size_t Character::oppositionSlots(bool left) const {
    return data().asset->arms[left?1:0].oppositionSlots;
}

int Character::handDigit(uint32_t index,bool left) const {
    return data().asset->handDigit(index,left);
}

int CharacterAsset::handDigit(uint32_t index,bool left) const {
    const auto& a=*this;
    const auto& arm=a.arms[left?1:0];
    const auto& v=a.vertices.at(index);
    float weight[5]{};
    for(int j=0;j<4;++j) {
        const auto slot=v.joints[j];
        if(slot>=a.slots.size()) {
            auto id=slot-a.slots.size();
            if(id>=a.extra.size()||a.extra[id].side!=arm.side)continue;
            const auto& e=a.extra[id];
            weight[e.bend.digit]+=v.weights[j]*e.influence;
            if(e.influence<1&&e.original>=int(a.slots.size()))
                weight[a.extra[e.original-a.slots.size()].bend.digit]+=v.weights[j]*(1-e.influence);
        } else for(const auto& f:arm.fingers)
            if(a.slots[slot].node==f.joint)weight[f.digit]+=v.weights[j];
    }
    const auto max=std::max_element(weight,weight+5);
    return *max>=.45f?int(max-weight):-1;
}
} // namespace studio
