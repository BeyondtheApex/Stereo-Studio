#include "Stage.hpp"
#include "runtime/World.hpp"
#include <glm/gtc/constants.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
namespace studio {
namespace {
using glm::vec3;using glm::vec4;using glm::vec2;
constexpr float pi=glm::pi<float>(),turn=pi*2;
struct Paint {vec3 rgb;float rough=.5f;float kind=0.f;};
struct Builder {
    Mesh mesh;
    uint32_t vert(vec3 p,vec3 n,Paint a,float object=0){
        auto i=uint32_t(mesh.vertices.size());
        mesh.vertices.push_back({vec4(p,object),vec4(glm::normalize(n),a.kind),{1,0,0,1},vec4(a.rgb,a.rough)});
        return i;
    }
    void face(uint32_t x,uint32_t y,uint32_t z,uint32_t w){
        mesh.indices.insert(mesh.indices.end(),{x,y,z,x,z,w});
    }
    void quad(vec3 a,vec3 b,vec3 c,vec3 d,vec3 n,Paint m){
        auto first=vert(a,n,m);vert(b,n,m);vert(c,n,m);vert(d,n,m);
        face(first,first+1,first+2,first+3);
    }
    void box(vec3 c,vec3 size,Paint m,float yaw=0){
        vec3 axes[]={{std::cos(yaw),0,-std::sin(yaw)},{0,1,0},{std::sin(yaw),0,std::cos(yaw)}};
        for(int i=0;i<3;++i)for(int sign:{-1,1}){
            int j=(i+1)%3,k=(i+2)%3;
            vec3 n=axes[i]*float(sign),center=c+n*size[i]*.5f;
            vec3 x=axes[j]*size[j]*.5f,z=axes[k]*size[k]*.5f*float(sign);
            quad(center-x-z,center+x-z,center+x+z,center-x+z,n,m);
        }
    }
    void orb(vec3 c,vec3 r,Paint m,int u=32,int v=20,float obj=0){
        auto start=uint32_t(mesh.vertices.size());
        for(int i=0;i<=v;++i){
            float lat=pi*(float(i)/v-.5f);
            for(int j=0;j<=u;++j){
                float a=turn*j/u;
                vec3 n{std::cos(lat)*std::cos(a),std::sin(lat),std::cos(lat)*std::sin(a)};
                vert(c+r*n,n/r,m,obj);
                auto h=start+uint32_t(i*(u+1)+j);
                if(i<v&&j<u)face(h,h+u+1,h+u+2,h+1);
            }
        }
    }
    void cylinder(vec3 p,vec3 q,float r0,float r1,Paint m,int segments=40,bool caps=true){
        auto up=glm::normalize(q-p),x=glm::normalize(glm::cross(up,std::abs(up.x)<.9f?vec3(1,0,0):vec3(0,0,1))),z=glm::cross(up,x);
        for(int i=0;i<segments;i++){
            auto angle=[&](int k){return std::cos(turn*k/segments)*x+std::sin(turn*k/segments)*z;};
            auto a=angle(i),b=angle(i+1);
            auto na=a+up*((r0-r1)/glm::length(q-p)),nb=b+up*((r0-r1)/glm::length(q-p));
            auto id=vert(p+r0*a,na,m);
            vert(p+r0*b,nb,m);vert(q+r1*b,nb,m);vert(q+r1*a,na,m);
            face(id,id+1,id+2,id+3);
            if(caps){
                auto k=vert(p,-up,m);vert(p+r0*b,-up,m);vert(p+r0*a,-up,m);
                vert(q,up,m);vert(q+r1*a,up,m);vert(q+r1*b,up,m);
                mesh.indices.insert(mesh.indices.end(),{k,k+1,k+2,k+3,k+4,k+5});
            }
        }
    }
    void meshObject(const Instance& a,StagePart* part){
        auto start=uint32_t(mesh.vertices.size());
        Paint m{a.color,a.roughness,a.paint};
        switch(a.kind){
        case Instance::Box:box({},a.dimensions,m);break;
        case Instance::Sphere:orb({},a.dimensions,m,int(a.sides),std::max(3,int(a.sides*5/8)));break;
        case Instance::Tube:cylinder({},a.dimensions,a.radii.x,a.radii.y,m,int(a.sides),a.caps);break;
        case Instance::Mesh:{
            std::vector<vec3> normals(a.vertices.size());
            for(size_t i=0;i<a.indices.size();i+=3){
                auto x=a.indices[i],y=a.indices[i+1],z=a.indices[i+2];
                auto n=glm::cross(a.vertices[y]-a.vertices[x],a.vertices[z]-a.vertices[x]);
                normals[x]+=n;normals[y]+=n;normals[z]+=n;
            }
            for(size_t i=0;i<a.vertices.size();i++){
                vec3 n=normals[i];
                if(glm::dot(n,n)<1.e-13f)n={0,1,0};
                vert(a.vertices[i],n,m);
            }
            for(auto i:a.indices)mesh.indices.push_back(start+i);
            break;
        }}
        vec3 lo{std::numeric_limits<float>::max()},hi=-lo;
        const bool posed=a.object&&!a.relative;
        for(size_t i=start;i<mesh.vertices.size();++i){
            auto& v=mesh.vertices[i];
            if(part){
                lo=glm::min(lo,vec3(v.position));
                hi=glm::max(hi,vec3(v.position));
            }
            // Precompose local decorations once. The normal surface/shadow
            // vertex path then applies their parent pose directly from PhysX.
            if(posed)v.position.w=float(a.object);
            else {
                v.position=vec4(a.rotation*vec3(v.position)+a.center,float(a.object));
                v.normal=vec4(a.rotation*vec3(v.normal),v.normal.w);
            }
        }
        if(part){
            part->count=uint32_t(mesh.indices.size())-part->first;
            // Invert only the baked affine transform. The shader's localP
            // precedes dynamic body rotation, including parented parts.
            for(int j=0;j<3;++j)if(float span=hi[j]-lo[j];span>1e-7f){
                vec3 axis{};axis[j]=1.f/span;
                if(!posed)axis=a.rotation*axis;
                part->axes[j]=vec4(axis,-lo[j]/span-(posed?0.f:glm::dot(axis,a.center)));
            }
        }
    }
};
}
Mesh makeRoom(const Scene& scene,std::vector<uint32_t>* owners,StageIndex* layout){
    Builder b;
    if(owners)owners->clear();
    auto tag=[&](uint32_t index){
        if(owners)owners->resize(b.mesh.indices.size()/3,index);
    };
    const auto& c=scene.physics;
    auto& world=*scene.world;
    if(layout){layout->clear();layout->reserve(world.instances.size());}
    for(auto& obj:world.instances){
        if(!obj.visible||(obj.gate==Instance::Pad&&!c.enablePad)||
           (obj.gate==Instance::Wet&&!c.enableFluid)||(obj.gate==Instance::Dry&&c.enableFluid))continue;
        const auto id=uint32_t(&obj-world.instances.data())+1;
        StagePart* part=nullptr;
        if(layout&&id<world.names.size())
            part=&layout->emplace_back(StagePart{world.names[id],uint32_t(b.mesh.indices.size()),0});
        b.meshObject(obj,part);
        tag(id);
    }
    if(c.enableProp)b.orb({},vec3(c.propRadius),{world.color,.23f,world.propPaint},64,40,1);
    tag(0);
    if(c.enableHand&&scene.showProxy)b.orb({},vec3(c.handRadius),{{.85f,.29f,.04f},.48f,11},32,16,2);
    tag(noBody);
    return std::move(b.mesh);
}
} // namespace studio
