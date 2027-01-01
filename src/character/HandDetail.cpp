#include "Internal.hpp"
#include <algorithm>
#include <array>
#include <functional>
namespace studio {
using namespace rig;
void refineHandContours(CharacterBuilder& mesh,size_t nailBegin,const std::array<bool,2>& enabled);
namespace {
using glm::uvec3;
using glm::vec2;
// Work in millimetres at the reference height used by FingerFit. The
// original vertex layout, vertex IDs and raw glTF mesh stay intact.
constexpr float scaleMm=1720.f;
float quantile(std::vector<float>& values,float p){
    auto it=values.begin()+std::ptrdiff_t(float(values.size()-1)*p);
    std::nth_element(values.begin(),it,values.end());
    return *it;
}
struct NailFrame {
    vec3 center{},u{},v{},w{};
    float width{},length{};
    vec3 local(vec3 p)const{
        auto q=p-center;
        return {glm::dot(q,u),glm::dot(q,v),glm::dot(q,w)};
    }
    bool fit(std::span<const vec3> points,int d,float side){
        if(points.size()<48)return false;
        const bool thumb=d==0;
        vec3 along=thumb?unit(vec3(side*.45f,.76f,.39f),Y):
                   d==4?unit(vec3(-side*.40f,1,0),Y):Y;
        auto height=[&](vec3 p){return glm::dot(p,along);};
        auto peak=*std::ranges::max_element(points,{},height);
        const float far=height(peak);
        auto mid=[&](float near,float stop,float radius,vec3& out){
            vec3 lo(1000),hi(-1000);
            int n=0;
            for(auto p:points){
                const float h=far-height(p);
                if(h>=near&&h<=stop&&glm::distance(peak,p)<radius){
                    lo=glm::min(lo,p);hi=glm::max(hi,p);++n;
                }
            }
            out=.5f*(lo+hi);
            return n>=6;
        };
        vec3 tip,base;
        if(!mid(0,6.5f,14.f,tip)||!mid(10,20,24.f,base))return false;
        const auto axis=unit(tip-base,along);
        v=unit(glm::mix(along,axis,.6f),along);
        const vec3 dorsal=thumb?vec3(side,0,-.28f):-Z;
        u=unit(glm::cross(v,dorsal),X);
        w=unit(glm::cross(u,v),dorsal);
        // Measure the distal chart from a central cross section.
        float extent=-1000;
        for(auto p:points)if(glm::distance(peak,p)<16)extent=std::max(extent,glm::dot(p,v));
        std::vector<float> x;
        for(auto p:points){
            const auto h=extent-glm::dot(p,v);
            if(h>3&&h<16&&glm::distance(tip,p)<17.f)x.push_back(glm::dot(p-tip,u));
        }
        if(x.size()<20)return false;
        const float low=quantile(x,.05f),high=quantile(x,.95f);
        if(high-low<10||high-low>31)return false;
        const float r=std::clamp((high-low)*.5f,7.5f,11.5f);
        width=std::clamp(.55f*r,4.f,d==4?4.16f:thumb?6.1f:5.5f);
        length=width*(thumb?1.08f:d==4?1.09f:1.18f);
        center=tip+.5f*(high+low)*u+(extent-glm::dot(tip,v)-length-3.f)*v;
        return true;
    }
};
struct Hit {
    uvec3 tri{};
    vec3 bary{};
    float z=-1.e6f;
};
struct Face {
    uvec3 tri;
    vec3 p,a,b;
    float inverse;
    void sample(vec2 uv,Hit& hit)const{
        const auto d=uv-vec2(p);
        const float s=(d.x*b.y-d.y*b.x)*inverse;
        const float t=(a.x*d.y-a.y*d.x)*inverse;
        if(s<-.00002f||t<-.00002f||s+t>1.00002f)return;
        const float z=p.z+s*a.z+t*b.z;
        if(z<=hit.z)return;
        auto bary=glm::max(vec3(1-s-t,s,t),vec3(0));
        hit={tri,bary/(bary.x+bary.y+bary.z),z};
    }
};
// Merge barycentric skin influences and keep the strongest four weights.
CharacterVertex anchor(const CharacterAsset& mesh,const Hit& hit) {
    CharacterVertex out;
    std::array<std::pair<float,uint32_t>,12> groups{};
    int n=0;
    out.position=vec4(0);
    for(int c=0;c<3;++c){
        const auto& v=mesh.vertices[hit.tri[c]];
        out.position+=v.position*hit.bary[c];
        for(int j=0;j<4;++j){
            const float w=hit.bary[c]*v.weights[j];
            if(w<=0)continue;
            int k=0;
            while(k<n&&groups[k].second!=v.joints[j])++k;
            if(k==n)groups[n++]={w,v.joints[j]};
            else groups[k].first+=w;
        }
    }
    std::sort(groups.begin(),groups.end(),std::greater<>());
    for(int i=0;i<4;++i){
        out.joints[i]=groups[i].second;
        out.weights[i]=groups[i].first;
    }
    out.weights/=glm::dot(out.weights,vec4(1));
    out.position.w=1;
    return out;
}
class Palm {
    CharacterBuilder& mesh;
    bool left;
    float sign;
    mat4 toLocal{},toMesh{};
    std::vector<vec3> local;
    std::vector<int> labels;
    std::array<std::vector<vec3>,5> fingers;
    std::array<std::vector<uvec3>,5> faces;
    std::vector<uvec3>& drawn;
public:
    Palm(CharacterBuilder& owner,bool which,std::vector<uvec3>& added)
        :mesh(owner),left(which),sign(left?-1.f:1.f),drawn(added){}
    void build(){
        const auto& arm=mesh.arms[left?1:0];
        if(!arm.available()||!arm.oppositionSlots||!arm.fingers.empty())return;
        const auto& hand=mesh.nodes[arm.hand];
        const auto basis=mat3(hand.bind);
        const auto along=unit(basis*arm.center,Y);
        const auto across=unit(glm::cross(along,basis*arm.normal),X);
        const mat3 frame(across,along,glm::cross(across,along));
        auto origin=position(hand.bind)+basis*arm.center;
        int sid=-1;
        for(size_t i=0;i<mesh.slots.size();++i)if(mesh.slots[i].node==arm.hand){
            if(sid>=0)return;
            sid=int(i);
        }
        if(sid<0)return;
        local.resize(mesh.vertices.size());
        labels.resize(mesh.vertices.size(),-1);
        const float s=scaleMm/mesh.nativeHeight;
        toLocal=mat4(glm::transpose(frame)*s)*glm::translate(mat4(1),-origin)*mesh.palette[sid];
        if(std::abs(glm::determinant(mat3(toLocal)))<1.e-12f)return;
        toMesh=glm::inverse(toLocal);
        for(size_t i=0;i<local.size();++i){
            const auto d=mesh.handDigit(uint32_t(i),left);
            if(d<0)continue;
            const auto& v=mesh.vertices[i];
            if(v.uv.w!=0||(!mesh.morphRanges.empty()&&mesh.morphRanges[i].y))return;
            auto p=vec3(toLocal*v.position);
            if(!finite(p)||glm::dot(p,p)>180.f*180.f)continue;
            fingers[d].push_back(p);
            local[i]=p;
            labels[i]=d;
        }
        for(size_t i=0;i<mesh.indices.size();i+=3){
            uvec3 tri{mesh.indices[i],mesh.indices[i+1],mesh.indices[i+2]};
            int d=labels[tri.x];
            if(d>=0&&d==labels[tri.y]&&d==labels[tri.z])faces[d].push_back(tri);
        }
        for(int d=0;d<5;++d){
            NailFrame frame0;
            if(!frame0.fit(fingers[d],d,sign))continue;
            // A sparse tip may require a smaller bed. If any sample leaves
            // the measured dorsal patch, discard the entire attempt.
            for(float shrink:{1.f,.90f,.78f})if(addNail(d,frame0,shrink))break;
        }
    }
    bool addNail(int d,const NailFrame& frame,float shrink){
        std::vector<Face> triangles;
        for(auto t:faces[d]){
            const auto a=frame.local(local[t.x]);
            const auto b=frame.local(local[t.y]);
            const auto c=frame.local(local[t.z]);
            if(std::max({a.y,b.y,c.y})<-9||std::min({a.y,b.y,c.y})>9)continue;
            const auto area=glm::cross(b-a,c-a);
            if(area.z<.001f)continue;
            triangles.push_back({t,a,b-a,c-a,1.f/area.z});
        }
        constexpr int nx=8,ny=10,stride=nx+1,n=stride*(ny+1);
        std::array<CharacterVertex,n> vertices;
        std::array<vec3,n> p{};
        auto shape=[&](int j,int i){return p[std::clamp(j,0,ny)*stride+std::clamp(i,0,nx)];};
        for(int j=0;j<=ny;++j)for(int i=0;i<=nx;++i){
            const int k=j*stride+i;
            const float x=2.f*i/nx-1,y=2.f*j/ny-1;
            const vec2 query=shrink*vec2(frame.width*x*std::sqrt(1-.37f*y*y)*(1+.04f*y),
                                  frame.length*y*std::sqrt(1-.38f*x*x));
            Hit hit;
            for(auto& tri:triangles)tri.sample(query,hit);
            if(!std::isfinite(hit.z)||hit.z<-1||hit.z>15)return false;
            const float lift=.33f+.19f*(1-x*x)*(1-y*y)+.09f*glm::smoothstep(.36f,.84f,y);
            auto& v=vertices[k];
            v=anchor(mesh,hit);
            v.position+=toMesh*vec4(frame.w*lift,0);
            v.uv=vec4(float(i)/nx,float(j)/ny,0,0);
            p[k]=vec3(v.position);
        }
        const auto first=uint32_t(mesh.vertices.size());
        for(int j=0;j<=ny;++j)for(int i=0;i<=nx;++i){
            auto& v=vertices[j*stride+i];
            auto across=unit(shape(j,i+1)-shape(j,i-1),X);
            auto up=unit(shape(j+1,i)-shape(j-1,i),Y);
            v.normal=vec4(unit(glm::cross(across,up),Z),0);
            v.tangent=vec4(across,1);
            mesh.vertices.push_back(v);
            if(i<nx&&j<ny){
                const auto k=first+j*stride+i;
                drawn.push_back({k,k+1,k+stride});
                drawn.push_back({k+1,k+1+stride,k+stride});
            }
        }
        // Turn the outer ring into the skin so a grazing view cannot see
        // an open edge. Rim vertices use the same joints as the top.
        std::vector<uint32_t> border;
        for(int i=0;i<nx;++i)border.push_back(i);
        for(int j=0;j<ny;++j)border.push_back(j*stride+nx);
        for(int i=nx;i>0;--i)border.push_back(ny*stride+i);
        for(int j=ny;j>0;--j)border.push_back(j*stride);
        const auto rim=uint32_t(mesh.vertices.size());
        for(uint32_t i=0;i<border.size();++i){
            auto v=vertices[border[i]];
            v.position-=toMesh*vec4(frame.w*1.85f,0);
            mesh.vertices.push_back(v);
            const uint32_t next=(i+1)%uint32_t(border.size());
            drawn.push_back({first+border[i],rim+i,first+border[next]});
            drawn.push_back({rim+i,rim+next,first+border[next]});
        }
        return true;
    }
};
}
void CharacterBuilder::prepareHandDetail(){
    const size_t sourceVertices=vertices.size();
    std::array<bool,2> enabled{};
    std::vector<uvec3> nails;
    for(bool left:{false,true}){
        const auto before=nails.size();
        Palm(*this,left,nails).build();
        enabled[left]=before!=nails.size();
        if(!morphRanges.empty())morphRanges.resize(vertices.size(),glm::uvec2(0));
    }
    if(nails.empty())return;
    refineHandContours(*this,sourceVertices,enabled);
    const auto id=uint32_t(materials.size());
    CharacterMaterial nail{};
    nail.name="studio.nail";
    nail.kind=CharacterMaterial::Kind::Nail;
    // Neutral bed near the measured linear colour of the bundled hand atlases.
    nail.baseColor={.615f,.284f,.213f,1.f};
    nail.roughness=.34f;
    materials.push_back(nail);
    primitives.push_back({uint32_t(indices.size()),uint32_t(nails.size()*3),id});
    indices.reserve(indices.size()+3*nails.size());
    for(auto t:nails)indices.insert(indices.end(),{t.x,t.y,t.z});
}
}
