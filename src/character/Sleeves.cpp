#include "Internal.hpp"

#include <queue>
#include <unordered_map>

namespace studio {
using namespace rig;
namespace {
// Offline only. Weld UV splits, keeping the original rendering vertices
// and all UVs, normals, tangents and material boundaries intact.
struct Weld {
    int x{},y{},z{};
    bool operator==(const Weld&) const=default;
};
struct Hash {
    size_t operator()(const Weld& k) const noexcept {
        return (uint32_t(k.x)*73856093u)^(uint32_t(k.y)*19349663u)^(uint32_t(k.z)*83492791u);
    }
};
struct Point {
    vec3 position{};
    float arm{};
    int edge{none},region{none};
    float trunk{},sleeve{};
};
struct Edge { int to{},next{};float length{}; };
struct Graph {
    std::vector<Point> points;
    std::vector<Edge> edges;
    std::vector<int> welded;
    std::unordered_map<Weld,int,Hash> ids;
    explicit Graph(size_t count):welded(count,none){}
    void add(size_t i,vec3 p,float weight,float unitScale) {
        const vec3 v=glm::round(p*(1000000.f/unitScale));
        const Weld key{int(v.x),int(v.y),int(v.z)};
        const auto [it,fresh]=ids.emplace(key,int(points.size()));
        welded[i]=it->second;
        if(fresh)points.push_back({p,weight});
    }
    void link(int a,int b,float length) {
        auto& first=points[a].edge;
        edges.push_back({b,first,length});first=int(edges.size()-1);
    }
    void build(const std::vector<uint32_t>& indices) {
        for(size_t i=0;i<indices.size();i+=3) {
            std::array<int,3> tri{welded[indices[i]],welded[indices[i+1]],welded[indices[i+2]]};
            for(int j=0;j<3;++j) {
                int a=tri[j],b=tri[(j+1)%3];
                if(a==none||b==none||a==b)continue;
                float cost=glm::distance(points[a].position,points[b].position);
                link(a,b,cost);link(b,a,cost);
            }
        }
    }
    // Below the armpit the sleeve and the torso are distinct connected
    // surfaces, even where they are closer than one mesh edge in space.
    bool classify(float level,float& leak) {
        std::vector<int> component;
        size_t trunk=0,sleeve=0,wrong=0;
        for(int i=0;i<int(points.size());++i) {
            if(points[i].position.y>=level||points[i].region!=none)continue;
            component.clear();component.push_back(i);
            points[i].region=0;
            float sum=0;
            for(size_t start=0;start<component.size();++start) {
                const auto& here=points[component[start]];
                sum+=here.arm;
                for(int e=here.edge;e!=none;e=edges[e].next) {
                    const int id=edges[e].to;
                    auto& there=points[id];
                    if(there.position.y>=level||there.region!=none)continue;
                    there.region=0;
                    component.push_back(id);
                }
            }
            if(component.size()<64)continue;
            const auto mean=sum/float(component.size());
            if(mean>.30f&&mean<.70f)continue;
            const int role=mean>.5f?2:1;
            for(int j:component) {
                auto& p=points[j];p.region=role;
                if(role==1) {
                    ++trunk;
                    if(p.arm>.38f)++wrong;
                    leak=std::max(leak,p.arm);
                }else ++sleeve;
            }
        }
        return trunk>=128&&sleeve>=128&&wrong>=16&&wrong*100>=trunk;
    }
    void distances(int origin,float Point::*field,float limit) {
        using Entry=std::pair<float,int>;
        std::priority_queue<Entry,std::vector<Entry>,std::greater<Entry>> pending;
        for(int i=0;i<int(points.size());++i) {
            auto& p=points[i];
            if(p.region==origin) {
                p.*field=0;
                for(int e=p.edge;e!=none;e=edges[e].next)if(points[edges[e].to].region!=origin) {
                    pending.push({0.f,i});break;
                }
            }
            else p.*field=limit;
        }
        while(!pending.empty()) {
            const auto [dist,i]=pending.top();pending.pop();
            const auto& p=points[i];
            if(dist>p.*field)continue;
            for(int e=p.edge;e!=none;e=edges[e].next) {
                const auto& edge=edges[e];
                auto& value=points[edge.to].*field;
                if(dist+edge.length<value) {
                    value=dist+edge.length;
                    pending.push({value,edge.to});
                }
            }
        }
    }
};

CharacterSkinOverride compact(const CharacterVertex& source,const glm::uvec4& joints,vec4 weights,float blend) {
    struct Term {uint32_t slot{};float w{};};
    std::array<Term,8> entries{};
    int count=0;
    auto add=[&](uint32_t slot,float w) {
        if(w<=0)return;
        for(int j=0;j<count;++j)if(entries[j].slot==slot) {
            entries[j].w+=w;return;
        }
        entries[count++]={slot,w};
    };
    for(int i=0;i<4;++i) {
        add(source.joints[i],source.weights[i]*(1-blend));
        add(joints[i],weights[i]*blend);
    }
    std::sort(entries.begin(),entries.begin()+count,[](const Term& a,const Term& b){
        return a.w==b.w?a.slot<b.slot:a.w>b.w;
    });
    CharacterSkinOverride out;
    float sum=0;
    for(int j=0;j<4;++j) {
        out.joints[j]=entries[j].slot;
        out.weights[j]=entries[j].w;
        sum+=entries[j].w;
    }
    check(sum>tolerance&&finite(sum),"invalid sleeve skin weights");
    out.weights/=sum;
    return out;
}
} // namespace

void CharacterBuilder::prepareSleeves() {
    if(!options.stabilizeSleeves||spine==none||pelvisJoint==none)return;
    if(std::abs(glm::determinant(mat3(nodes[spine].bind)))<1.e-14f)return;
    sleeveUp=glm::inverse(mat3(nodes[spine].bind))*Y;
    // The closest two spine segments carry the trunk under the material.
    // Ambiguous duplicate skins need an authored solution, so leave them alone.
    auto slot=[&](int id) {
        int index=none;
        for(int i=0;i<int(slots.size());++i)if(slots[i].node==id) {
            if(index!=none)return none;
            index=i;
        }
        return index;
    };
    int mid=nodes[spine].parent;
    if(mid==none||mid==pelvisJoint)mid=spine;
    int base=nodes[mid].parent;
    if(base==none)base=pelvisJoint;
    int trunk0=slot(base),trunk1=slot(mid);
    if(trunk0==none||trunk1==none)return;
    const auto frame=glm::mat3_cast(glm::angleAxis(facing,Y));
    auto localPoint=[&](int node){return frame*(position(nodes[node].bind)-anchor);};
    const auto originalSlot=[&](uint32_t id)->int {
        if(id<slots.size())return int(id);
        if(id<slots.size()+extra.size())return none;
        const size_t index=size_t(id)-slots.size()-extra.size();
        return index<waist.helpers.size()?int(waist.helpers[index].slot):none;
    };
    for(int side=0;side<2;++side) {
        const auto& arm=arms[side];
        if(!arm.available())continue;
        const auto upper=slot(arm.upper),lower=slot(arm.lower),hand=slot(arm.hand);
        if(upper==none||lower==none||hand==none)continue;
        const auto shoulder=localPoint(arm.upper),elbow=localPoint(arm.lower),wrist=localPoint(arm.hand);
        const auto length=glm::distance(shoulder,elbow);
        if(length<.065f*nativeHeight||length>.28f*nativeHeight)continue;
        if(elbow.y>shoulder.y-.42f*length)continue;
        const auto along=unit(unit(elbow-shoulder,-Y)+unit(wrist-elbow,-Y),-Y);
        const float sign=side?1.f:-1.f;
        Graph g(vertices.size());
        for(size_t i=0;i<vertices.size();++i) {
            const auto& v=vertices[i];
            if(v.uv.w!=0)continue;
            const auto main=originalSlot(v.joints[0]);
            if(main==none)continue;
            const auto p=frame*(point(palette[main],vec3(v.position))-anchor);
            const float dy=(p.y-shoulder.y)/length;
            if(sign*p.x<.012f*nativeHeight||sign*p.x>.38f*nativeHeight||
               dy< -1.85f||dy>.7f||std::abs(p.z)>.17f*nativeHeight)continue;
            float weight=0;
            for(int k=0;k<4;++k) {
                const auto j=originalSlot(v.joints[k]);
                if(j==upper||j==lower||j==hand)weight+=v.weights[k];
            }
            g.add(i,p,weight,nativeHeight);
        }
        if(g.points.size()<256)continue;
        g.ids.clear();
        g.build(indices);
        if(!g.classify(shoulder.y-.94f*length,sleeveLeak[side]))continue;
        const auto limit=3.2f*length;
        g.distances(1,&Point::trunk,limit);
        g.distances(2,&Point::sleeve,limit);
        // Replace cross-surface leakage with geodesic attachment, a soft
        // transition over the shoulder cap and an elbow-axis blend. Outside
        // this band the original authored skin is used without any extra row.
        const float trunkLevel=localPoint(base).y;
        for(size_t i=0;i<vertices.size();++i) {
            const int id=g.welded[i];
            if(id==none)continue;
            const auto& sample=g.points[id];
            if(std::min(sample.trunk,sample.sleeve)>=limit)continue;
            auto& v=vertices[i];
            const auto p=sample.position;
            const auto height=(p.y-shoulder.y)/length;
            const auto delta=.5f*(sample.trunk-sample.sleeve)/length;
            const auto outer=sign*(p.x-shoulder.x)/length;
            const auto cap=glm::smoothstep(-.38f,.36f,outer);
            const auto fromArm=glm::mix(glm::smoothstep(-.51f,.61f,delta),cap,
                                        glm::smoothstep(-.26f,.31f,height));
            const auto distance=glm::dot(p-elbow,along)/length;
            const auto forearm=glm::smoothstep(-.54f,.54f,distance);
            const auto chest=glm::smoothstep(-.12f,.54f,(p.y-trunkLevel)/length);
            const float strength=glm::smoothstep(.019f*nativeHeight,.045f*nativeHeight,std::abs(p.x))*
                                 glm::smoothstep(-1.85f,-1.35f,height)*
                                 (1-glm::smoothstep(.09f,.41f,height))*
                                 (1-glm::smoothstep(.62f,.84f,distance));
            if(strength<=.0001f||std::max(fromArm,sample.arm)<.0001f)continue;
            const auto target=compact(v,glm::uvec4(upper,lower,trunk0,trunk1),
                vec4(fromArm*(1-forearm),fromArm*forearm,(1-fromArm)*(1-chest),(1-fromArm)*chest),strength);
            float difference=0;
            for(int j=0;j<4;++j) {
                float w=0;
                for(int k=0;k<4;++k)if(target.joints[k]==v.joints[j])w+=target.weights[k];
                difference+=std::abs(v.weights[j]-w);
            }
            if(difference<=.0001f)continue;
            check(overrides.size()<16777216,"sleeve index exceeds exact float range");
            overrides.push_back(target);
            ++sleeveCount[side];
            v.uv.w=(side?-1.f:1.f)*float(overrides.size());
        }
    }
}

void Character::Data::updateSleeves(bool bindPose) {
    sleeve=vec2(0);
    if(bindPose||asset->overrides.empty())return;
    const auto up=unit(mat3(world[asset->spine])*asset->sleeveUp,Y);
    for(int side=0;side<2;++side)if(asset->sleeveCount[side]) {
        const auto& a=asset->arms[side];
        const auto direction=unit(joint(a.lower)-joint(a.upper),-up);
        // Relative to the trunk, so leaning, yaw and the scene's placement
        // cannot activate a correction for a hanging arm.
        sleeve[side]=glm::smoothstep(-.76f,-.27f,glm::dot(up,direction));
    }
}
} // namespace studio
