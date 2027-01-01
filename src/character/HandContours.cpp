#include "Internal.hpp"
#include <algorithm>
#include <array>
#include <unordered_map>
namespace studio {
using namespace rig;
namespace {
using glm::uvec3;
constexpr uint32_t missing=UINT32_MAX;
constexpr int samples=5;
// The first three palettes fit the open, half-closed and closed hand.
// Two alternating full curls guard against independent finger controls.
using Palette=std::array<std::vector<mat4>,samples>;
struct Probe {
    std::array<vec3,samples> p,n;
};
struct Edge {
    CharacterVertex vertex{};
    Probe sample{};
    uint32_t id{missing};
    int8_t winding{};
    uint8_t count{};
    bool keep{},boundary{};
};
using Edges=std::unordered_map<uint64_t,Edge>;
uint64_t key(uint32_t a,uint32_t b) {
    return (uint64_t(std::min(a,b))<<32)|std::max(a,b);
}
void makePalette(const CharacterBuilder& mesh,const Arm& arm,const mat4& frame,Palette& output){
    const auto& slots=mesh.slots;
    const auto& extra=mesh.extra;
    for(int k=0;k<samples;++k){
        auto& rows=output[k];
        rows=mesh.palette;
        rows.resize(slots.size()+extra.size(),mat4(1));
        for(size_t i=0;i<extra.size();++i){
            const auto& e=extra[i];
            if(e.side!=arm.side)continue;
            const auto& b=e.bend;
            const float curl=k<=2?k*.5f:float((k+b.digit)%2);
            auto& m=rows[slots.size()+i];
            if(e.original!=none)m=rows[e.original];
            else if(curl==0)m=rows[b.parent];
            else{
                const auto& skin=slots[b.parent<slots.size()?b.parent:extra[b.parent-slots.size()].bend.parent];
                const mat4 h=b.parent<slots.size()?mesh.nodes[arm.hand].bind:rows[b.parent]*glm::inverse(skin.inverseBind);
                m=h*rotateAt(b.pivot,glm::angleAxis(curl*b.angle,b.axis))*skin.inverseBind;
            }
        }
        for(auto& m:rows)m=frame*m;
    }
}
mat4 skin(const CharacterVertex& v,std::span<const mat4> rows){
    mat4 m(0);
    for(int k=0;k<4;++k)if(v.weights[k]>0)m+=v.weights[k]*rows[v.joints[k]];
    return m;
}
Probe project(const CharacterVertex& v,const Palette& rows){
    Probe out;
    for(int k=0;k<samples;++k){
        auto m=skin(v,rows[k]);
        out.p[k]=m*v.position;
        out.n[k]=unit(mat3(m)*vec3(v.normal),Z);
    }
    return out;
}
// Cubic point-normal edge at one half. Bound the displacement on noisy scans.
vec3 curve(vec3 d,vec3 a,vec3 b){
    auto delta=(glm::dot(d,b)*b-glm::dot(d,a)*a)*.125f;
    return delta*std::min(1.f,.95f/std::max(glm::length(delta),.00001f));
}
bool weights(CharacterVertex& result,const CharacterVertex& a,const CharacterVertex& b,float t){
    result.weights=vec4(0);
    int n=0;
    for(auto* source:{&a,&b})for(int j=0;j<4;++j){
        if(source->weights[j]==0)continue;
        const auto joint=source->joints[j];
        int i=0;
        while(i<n&&result.joints[i]!=joint)++i;
        if(i==n){
            if(n>=4)return false;
            result.joints[n++]=joint;
        }
        result.weights[i]+=(source==&a?1-t:t)*source->weights[j];
    }
    result.weights/=glm::dot(result.weights,vec4(1));
    return true;
}
bool candidate(Edge& edge,const CharacterVertex& a,const CharacterVertex& b,
               const Probe& l,const Probe& r,const Palette& rows){
    const auto chord=r.p[0]-l.p[0];
    const float len=glm::length(chord);
    if(len<4.75f||len>25.f||glm::dot(l.n[0],r.n[0])<.05f)return false;
    std::array<vec3,samples> target;
    float sag=0,reach=0;
    for(int k=0;k<samples;++k){
        const auto line=r.p[k]-l.p[k];
        auto d=curve(line,l.n[k],r.n[k]);
        target[k]=.5f*(r.p[k]+l.p[k])+d;
        if(k>=3)continue;
        sag=std::max(sag,glm::length(d));
        reach=std::max(reach,glm::length(line));
    }
    if(sag<.115f&&reach<7.6f)return false;
    auto& v=edge.vertex;
    const mat3 transform(skin(a,rows[0]));
    if(std::abs(glm::determinant(transform))<1.e-10f)return false;
    const auto inverse=glm::inverse(transform);
    v.position=.5f*(a.position+b.position)+vec4(inverse*curve(chord,l.n[0],r.n[0]),0);
    v.normal=vec4(unit(vec3(a.normal+b.normal),vec3(a.normal)),0);
    auto tangent=vec3(a.tangent+b.tangent);
    auto normal=vec3(v.normal);
    tangent-=normal*glm::dot(normal,tangent);
    v.tangent=vec4(unit(tangent,perpendicular(normal)),a.tangent.w);
    v.uv=.5f*(a.uv+b.uv);
    // Fit a small bind-position offset (mm in the palm frame) and one
    // coefficient for the two skin-weight sets. The Jacobian is evaluated
    // about the equal-weight point. Test the actual result after fitting.
    mat4 system(0);
    vec4 rhs(0);
    system[0][0]=system[1][1]=system[2][2]=.28f;
    system[3][3]=3.f;
    for(int k=0;k<3;++k){
        const auto lskin=skin(a,rows[k]),rskin=skin(b,rows[k]);
        const auto mid=(lskin+rskin)*.5f;
        const auto rotate=mat3(mid)*inverse;
        const auto slope=vec3((rskin-lskin)*v.position);
        const glm::mat4x3 J(rotate[0],rotate[1],rotate[2],slope);
        const auto error=target[k]-vec3(mid*v.position);
        system+=glm::transpose(J)*J;
        rhs+=glm::transpose(J)*error;
    }
    const vec4 x=glm::inverse(system)*rhs;
    if(!finite(x))return false;
    const vec3 delta=vec3(x)*std::min(1.f,.58f/std::max(.0001f,glm::length(vec3(x))));
    v.position+=vec4(inverse*delta,0);
    const float t=glm::clamp(.5f+x.w,.24f,.76f);
    if(!weights(v,a,b,t))return false;
    edge.sample=project(v,rows);
    for(int k=0;k<samples;++k){
        if(!finite(edge.sample.p[k])||glm::distance(edge.sample.p[k],target[k])>(k>=3?1.5f:.85f))return false;
    }
    return true;
}
using Split=std::array<Edge*,3>;
template<class Emit>
void split(const Split& e,Emit emit){
    const int count=int(e[0]!=nullptr)+int(e[1]!=nullptr)+int(e[2]!=nullptr);
    if(!count){emit(0,1,2);return;}
    if(count==3){emit(0,3,5);emit(1,4,3);emit(2,5,4);emit(3,4,5);return;}
    int a=0;
    if(count==1){
        while(!e[a])++a;
        const int b=(a+1)%3,c=(a+2)%3;
        emit(a,3+a,c);emit(3+a,b,c);
        return;
    }
    while(!(e[a]&&e[(a+2)%3]))++a;
    const int b=(a+1)%3,c=(a+2)%3;
    emit(a,3+a,3+c);
    emit(3+a,b,c);
    emit(3+a,c,3+c);
}

// Every remaining subset must have valid winding, since a neighbouring
// triangle may veto one of our split edges later in the import.
bool admissible(const Split& possible,const std::array<const Probe*,6>& points){
    int mask=0;
    for(int i=0;i<3;++i)if(possible[i])mask|=1<<i;
    for(int m=mask;m;m=(m-1)&mask){
        Split chosen{};
        for(int i=0;i<3;++i)if(m&(1<<i))chosen[i]=possible[i];
        bool good=true;
        for(int k=0;k<samples;++k){
            const auto cross=[&](int a,int b,int c){
                auto p=points[a]->p[k];
                return glm::cross(points[b]->p[k]-p,points[c]->p[k]-p);
            };
            const auto full=cross(0,1,2);
            const float aa=glm::dot(full,full);
            if(aa<.01f)return false;
            const auto mean=points[0]->n[k]+points[1]->n[k]+points[2]->n[k];
            if(glm::dot(unit(full,vec3(0)),unit(mean,vec3(0)))<.40f)return false;
            split(chosen,[&](int a,int b,int c){
                auto part=cross(a,b,c);
                const float ab=glm::dot(full,part);
                // Limit the normal turn to acos(.75) per pass. A steep
                // split can shade like a crease next to an untouched UV seam.
                if(ab<.075f*aa||ab*ab<.5625f*aa*glm::dot(part,part))good=false;
            });
            if(!good)return false;
        }
    }
    return true;
}
struct Region {
    std::vector<uint32_t> match;
    std::vector<Probe> sample;
    std::vector<uint8_t> eligible;
    std::vector<uvec3> faces;
    std::vector<int> label;
    Edges links;
    Palette palette;

    void collect(const CharacterBuilder& mesh,size_t count,size_t nailBegin,size_t nailEnd,bool left){
        const auto& arm=mesh.arms[left?1:0];
        if(!arm.available()||!arm.oppositionSlots||!arm.fingers.empty())return;
        int wrist=-1;
        for(size_t i=0;i<mesh.slots.size();++i)if(mesh.slots[i].node==arm.hand){
            if(wrist>=0)return;
            wrist=int(i);
        }
        if(wrist<0)return;
        const auto& hand=mesh.nodes[arm.hand];
        const auto basis=mat3(hand.bind);
        const auto along=unit(basis*arm.center,Y);
        const auto across=unit(glm::cross(along,basis*arm.normal),X);
        const mat3 frame(across,along,glm::cross(across,along));
        auto origin=position(hand.bind)+basis*arm.center;
        const float s=1720.f/mesh.nativeHeight;
        auto view=mat4(glm::transpose(frame)*s)*glm::translate(mat4(1),-origin);
        makePalette(mesh,arm,view,palette);
        // Ignore overrides, morphs, the thumb surface and
        // vertices that also depend on the forearm or another skin.
        auto allowed=[&](uint32_t slot){
            if(slot<mesh.slots.size())return int(slot)==wrist;
            const auto i=slot-mesh.slots.size();
            if(i>=mesh.extra.size())return false;
            const auto& e=mesh.extra[i];
            return e.side==arm.side&&e.original==none;
        };
        std::array<float,5> limit{};
        match.resize(count,missing);
        for(size_t i=0;i<count;++i){
            if(i>=nailBegin&&i<nailEnd)continue;
            const auto& v=mesh.vertices[i];
            if(v.uv.w!=0||(!mesh.morphRanges.empty()&&mesh.morphRanges[i].y))continue;
            bool valid=true;
            for(int j=0;j<4;++j)if(v.weights[j]>0&&!allowed(v.joints[j])){valid=false;break;}
            if(!valid)continue;
            auto probe=project(v,palette);
            const auto p=probe.p[0];
            if(!finite(p)||glm::dot(p,p)>180.f*180.f)continue;
            const int d=mesh.handDigit(uint32_t(i),left);
            if(d==0)continue;
            if(d>0)limit[d]=std::max(limit[d],p.y);
            match[i]=uint32_t(sample.size());
            sample.push_back(probe);
            label.push_back(d);
        }
        for(size_t i=0;i<sample.size();++i){
            const auto p=sample[i].p[0];
            const auto n=sample[i].n[0];
            int d=label[i];
            eligible.push_back(p.y>-16&&p.z<2&&n.z<.22f&&(d<0||p.y<limit[d]-21));
        }
        for(size_t i=0;i<mesh.indices.size();i+=3){
            uvec3 t{mesh.indices[i],mesh.indices[i+1],mesh.indices[i+2]};
            if(match[t.x]==missing&&match[t.y]==missing&&match[t.z]==missing)continue;
            for(int j=0;j<3;++j){
                auto a=t[j],b=t[(j+1)%3],c=t[(j+2)%3];
                if(match[a]==missing||match[b]==missing||!eligible[match[a]]||!eligible[match[b]])continue;
                auto& e=links[key(a,b)];
                if(match[c]==missing||e.count>=2)e.boundary=true;
                else{
                    ++e.count;
                    if(a<b)++e.winding;else --e.winding;
                }
            }
            if(match[t.x]!=missing&&match[t.y]!=missing&&match[t.z]!=missing)
                faces.push_back(t);
        }
    }

    // Non-rigid skinning can rotate the geometric contour farther than the
    // interpolated shading normal. Estimate that change from each incident
    // face in the curl samples, ignoring flipped or degenerate neighbours.
    void geometricNormals(){
        std::vector<vec3> sum(sample.size());
        for(int k=1;k<samples;++k){
            std::fill(sum.begin(),sum.end(),vec3(0));
            for(auto t:faces){
                for(int j=0;j<3;++j)t[j]=match[t[j]];
                for(int j=0;j<3;++j){
                    const auto& s=sample[t[j]];
                    const vec3 a=sample[t[(j+1)%3]].p[k]-s.p[k];
                    const vec3 b=sample[t[(j+2)%3]].p[k]-s.p[k];
                    const auto contribution=glm::cross(unit(a,vec3(0)),unit(b,vec3(0)));
                    if(glm::dot(s.n[k],contribution)>.08f)sum[t[j]]+=contribution;
                }
            }
            for(size_t i=0;i<sample.size();++i){
                auto& n=sample[i].n[k];
                n=unit(glm::mix(n,unit(sum[i],n),.78f),n);
            }
        }
    }
    void fit(const CharacterBuilder& mesh,Edges& approved){
        geometricNormals();
        for(auto& [pair,e]:links){
            if(e.count!=2||e.winding||e.boundary)continue;
            const auto a=uint32_t(pair>>32),b=uint32_t(pair);
            const auto& l=mesh.vertices[a];
            const auto& r=mesh.vertices[b];
            if(l.tangent.w!=r.tangent.w)continue;
            e.keep=candidate(e,l,r,sample[match[a]],sample[match[b]],palette);
        }
        for(auto t:faces){
            Split selected{};
            std::array<const Probe*,6> points{};
            for(int i=0;i<3;++i){
                points[i]=&sample[match[t[i]]];
                auto it=links.find(key(t[i],t[(i+1)%3]));
                if(it!=links.end()&&it->second.keep){
                    selected[i]=&it->second;
                    points[i+3]=&it->second.sample;
                }
            }
            if(!admissible(selected,points))
                for(auto* e:selected)if(e)e->keep=false;
        }
        for(auto& [pair,e]:links)if(e.keep)approved.emplace(pair,e);
    }
};

void refineStep(CharacterBuilder& mesh,size_t nailBegin,size_t nailEnd,const std::array<bool,2>& enabled){
    const auto sourceVertices=mesh.vertices.size();
    Edges approved;
    for(bool left:{false,true}){
        if(!enabled[left])continue;
        Region patch;
        patch.collect(mesh,sourceVertices,nailBegin,nailEnd,left);
        patch.fit(mesh,approved);
    }
    if(approved.empty())return;
    std::vector<uint8_t> mark(sourceVertices);
    for(auto& [pair,e]:approved)mark[uint32_t(pair>>32)]=mark[uint32_t(pair)]=1;
    // Interpolate both triangles sharing each interior edge. Never weld
    // duplicate UV seam vertices or split a single open boundary edge.
    std::vector<uint32_t> indices;
    indices.reserve(mesh.indices.size()+6*approved.size());
    mesh.vertices.reserve(mesh.vertices.size()+approved.size());
    for(auto& primitive:mesh.primitives){
        const auto start=uint32_t(indices.size());
        const auto end=primitive.firstIndex+primitive.indexCount;
        for(uint32_t i=primitive.firstIndex;i<end;i+=3){
            std::array<uint32_t,6> t{mesh.indices[i],mesh.indices[i+1],mesh.indices[i+2]};
            if(!mark[t[0]]&&!mark[t[1]]&&!mark[t[2]]){
                indices.insert(indices.end(),{t[0],t[1],t[2]});
                continue;
            }
            Split e{};
            for(int j=0;j<3;++j){
                auto at=approved.find(key(t[j],t[(j+1)%3]));
                if(at==approved.end())continue;
                auto& edge=at->second;
                if(edge.id==missing){
                    edge.id=uint32_t(mesh.vertices.size());
                    mesh.vertices.push_back(edge.vertex);
                }
                t[j+3]=edge.id;
                e[j]=&edge;
            }
            split(e,[&](int a,int b,int c){indices.insert(indices.end(),{t[a],t[b],t[c]});});
        }
        primitive.firstIndex=start;
        primitive.indexCount=uint32_t(indices.size())-start;
    }
    mesh.indices.swap(indices);
    if(!mesh.morphRanges.empty())mesh.morphRanges.resize(mesh.vertices.size(),glm::uvec2(0));
}
} // namespace

void refineHandContours(CharacterBuilder& mesh,size_t nailBegin,const std::array<bool,2>& enabled){
    // The second pass revisits only edges still above the size threshold.
    const size_t nailEnd=mesh.vertices.size();
    refineStep(mesh,nailBegin,nailEnd,enabled);
    if(mesh.vertices.size()==nailEnd)return;
    refineStep(mesh,nailBegin,nailEnd,enabled);
}
} // namespace studio
