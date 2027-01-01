#include "HandProbe.hpp"
#include "Internal.hpp"
#include "SurfaceFeatures.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace studio {
namespace {
using glm::vec3;
using glm::dvec3;
using glm::uvec3;
constexpr uint32_t perBlock=64;
constexpr uint32_t missing=~0u;
bool valid(vec3 p){return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z);}
struct JointBox {
    uint32_t joint;
    vec3 mid,extent;
};
struct Group {
    uint32_t vertex,face,box;
    uint16_t vertices,faces,boxes;
};
struct Triangle {
    uint8_t i,j,k;
};
int faceIndex(dvec3 q){
    const int xy=q.y>q.x?1:0;
    return q.z>q[xy]?2:xy;
}
double boxDistance(dvec3 q){
    const double maxPlane=q[faceIndex(q)];
    return maxPlane>0?glm::length(glm::max(q,dvec3(0))):maxPlane;
}
double norm2(dvec3 p){return glm::dot(p,p);}

template<bool sphere>
struct Query {
    vec3 center;
    glm::dmat3 axes;
    dvec3 half;
    double radius;
    float margin;
    double gap=std::numeric_limits<double>::infinity();
    dvec3 point{};
    uint32_t vertex=missing;

    dvec3 local(vec3 p)const{
        const auto delta=dvec3(p)-dvec3(center);
        if constexpr(sphere)return delta;
        else return glm::transpose(axes)*delta;
    }
    // A separating plane for *all* joint boxes also separates every
    // nonnegative normalized skin blend. The plane need not be optimal.
    bool needed(const JointBox* boxes,const glm::mat4* palette,uint32_t count)const{
        if(!count||vertex==missing)return true;
        vec3 n{};
        float edge=0;
        for(uint32_t j=0;j<count;++j){
            const auto& box=boxes[j];
            const auto& m=palette[box.joint];
            const auto centerRel=vec3(m*glm::vec4(box.mid,1))-center;
            if(j==0){
                if constexpr(sphere){
                    n=centerRel;
                    edge=glm::length(n)*float(radius+gap+margin);
                }else{
                    const auto p=glm::transpose(axes)*dvec3(centerRel);
                    const int k=faceIndex(glm::abs(p)-half);
                    n=vec3(axes[k])*(p[k]>=0?1.f:-1.f);
                    edge=float(half[k]+gap+margin);
                }
            }
            const auto extent=glm::dot(glm::abs(n*glm::mat3(m)),box.extent);
            if(!(glm::dot(centerRel,n)-extent>edge))return true;
        }
        return false;
    }
    void corner(dvec3 p,uint32_t index){
        const double d=sphere?glm::length(p)-radius:boxDistance(glm::abs(p)-half);
        if(d<gap){gap=d;point=p;vertex=index;}
    }
    // A triangle can graze an edge, or contain the closest point in its
    // interior. A point-only query can miss these even on dense scans.
    int triangle(dvec3 a,dvec3 b,dvec3 c){
        const auto lo=glm::min(a,glm::min(b,c));
        const auto hi=glm::max(a,glm::max(b,c));
        const auto toward=glm::max(dvec3(0),glm::max(lo,-hi));
        dvec3 q{};
        double d{};
        if constexpr(sphere){
            const double reach=radius+gap;
            if(norm2(toward)>=reach*reach)return -1;
            q=surface_detail::nearestToOrigin(a,b,c);
            d=glm::length(q)-radius;
        }else{
            if(boxDistance(toward-half)>=gap)return -1;
            dvec3 box{};
            d=surface_detail::signedBoxGap(a,b,c,half,q,box);
        }
        if(d>=gap)return -1;
        gap=d;point=q;
        const auto da=norm2(q-a),db=norm2(q-b),dc=norm2(q-c);
        return da<=db&&da<=dc?0:db<=dc?1:2;
    }
    HandHit result(const Character& actor,bool left)const{
        if(vertex==missing)return {};
        dvec3 n{};
        if constexpr(sphere){
            const auto r=glm::length(point);
            n=r>1.e-15?point/r:dvec3(0,1,0);
        }else{
            n=point-glm::clamp(point,-half,half);
            const auto r=glm::length(n);
            if(r>1.e-12)n/=r;
            else{
                const int k=faceIndex(glm::abs(point)-half);
                n=dvec3(0);
                n[k]=point[k]>=0?1:-1;
            }
        }
        return {float(gap),vec3(dvec3(center)+axes*point),vec3(dvec3(center)+axes*(point-gap*n)),
                vec3(axes*n),actor.handDigit(vertex,left)};
    }
};

} // namespace
struct HandProbe::Data {
    std::shared_ptr<const CharacterAsset> asset;
    bool left;
    std::vector<uint32_t> vertices;
    std::vector<Triangle> triangles;
    std::vector<Group> groups;
    std::vector<JointBox> boxes;
    Data(const Character& actor,bool leftHand):asset(actor.data().asset),left(leftHand){
        const auto reference=actor.instance();
        const auto faces=reference.handTriangles(left);
        if(faces.empty())return;
        const auto& mesh=reference.vertices();
        const auto& morph=reference.morphRanges();
        struct Ordered {uvec3 t;vec3 p;};
        std::vector<Ordered> order;
        order.reserve(faces.size());
        for(auto t:faces)order.push_back({t,reference.surfacePoint(t.x)+reference.surfacePoint(t.y)+reference.surfacePoint(t.z)});
        std::vector<uint32_t> slots(mesh.size(),missing);
        triangles.reserve(faces.size());
        // Split nearby faces together in the default pose. Each group has
        // its own compact corner indices and bounded per-query stack space.
        auto partition=[&](auto&& self,size_t from,size_t to)->void {
            if(to-from>perBlock){
                auto lo=order[from].p,hi=lo;
                for(auto i=from+1;i<to;++i){
                    lo=glm::min(lo,order[i].p);
                    hi=glm::max(hi,order[i].p);
                }
                const int k=faceIndex(hi-lo);
                const auto mid=(from+to)/2;
                std::nth_element(order.begin()+from,order.begin()+mid,order.begin()+to,
                    [k](const auto& a,const auto& b){return a.p[k]<b.p[k];});
                self(self,from,mid);self(self,mid,to);
                return;
            }
            Group g{uint32_t(vertices.size()),uint32_t(triangles.size()),uint32_t(boxes.size())};
            bool deform=false;
            auto include=[&](uint32_t index){
                if(slots[index]!=missing)return uint8_t(slots[index]);
                auto& v=mesh[index];
                slots[index]=uint32_t(vertices.size())-g.vertex;
                vertices.push_back(index);
                deform|=v.uv.w!=0||(!morph.empty()&&morph[index].y!=0);
                const vec3 p(v.position);
                for(int j=0;j<4;++j)if(v.weights[j]>0){
                    auto k=g.box;
                    while(k<boxes.size()&&boxes[k].joint!=v.joints[j])++k;
                    if(k==boxes.size())boxes.push_back({v.joints[j],p,p});
                    else{
                        auto& b=boxes[k];
                        b.mid=glm::min(b.mid,p);
                        b.extent=glm::max(b.extent,p);
                    }
                }
                return uint8_t(slots[index]);
            };
            for(auto i=from;i<to;++i){
                const auto t=order[i].t;
                triangles.push_back({include(t.x),include(t.y),include(t.z)});
            }
            for(size_t i=g.vertex;i<vertices.size();++i)slots[vertices[i]]=missing;
            // Morph targets and alternative shoulder weights can move
            // vertices outside the bind boxes. Always sample those groups.
            if(deform)boxes.resize(g.box);
            for(size_t i=g.box;i<boxes.size();++i){
                auto& b=boxes[i];
                const auto low=b.mid,high=b.extent;
                b.mid=(low+high)*.5f;
                b.extent=(high-low)*.5f+.000003f*glm::max(glm::abs(low),glm::abs(high));
            }
            g.vertices=uint16_t(vertices.size()-g.vertex);
            g.faces=uint16_t(triangles.size()-g.face);
            g.boxes=uint16_t(boxes.size()-g.box);
            groups.push_back(g);
        };
        partition(partition,0,order.size());
        vertices.shrink_to_fit();boxes.shrink_to_fit();
    }

    template<bool sphere>
    HandHit sample(const Character& actor,Query<sphere> query)const{
        if(actor.data().asset!=asset)throw std::invalid_argument("Rebind the hand probe after changing assets");
        const auto* palette=actor.skinMatrices().data();
        // Set a tight but attainable upper bound before traversing groups.
        for(size_t i=1;i<groups.size();i+=3){
            const auto id=vertices[groups[i].vertex];
            query.corner(query.local(actor.surfacePoint(id)),id);
        }
        std::array<dvec3,perBlock*3> points;
        for(const auto& g:groups){
            if(g.boxes&&!query.needed(boxes.data()+g.box,palette,g.boxes))continue;
            const auto* ids=vertices.data()+g.vertex;
            for(uint32_t i=0;i<g.vertices;++i){
                points[i]=query.local(actor.surfacePoint(ids[i]));
                query.corner(points[i],ids[i]);
            }
            for(uint32_t i=0;i<g.faces;++i){
                const auto t=triangles[g.face+i];
                const auto n=query.triangle(points[t.i],points[t.j],points[t.k]);
                if(n>=0)query.vertex=ids[n==0?t.i:n==1?t.j:t.k];
            }
        }
        return query.result(actor,left);
    }
};

void HandProbe::bind(const Character& actor,bool left){
    if(data_&&data_->left==left&&actor.data().asset==data_->asset)return;
    data_=std::make_shared<Data>(actor,left);
}
size_t HandProbe::triangleCount()const noexcept{return data_?data_->triangles.size():0;}
size_t HandProbe::storageBytes()const noexcept{
    return data_?sizeof(Data)+data_->vertices.capacity()*sizeof(uint32_t)+data_->groups.capacity()*sizeof(Group)+
        data_->boxes.capacity()*sizeof(JointBox)+data_->triangles.capacity()*sizeof(Triangle):0;
}
HandHit HandProbe::sphere(const Character& actor,vec3 center,float radius)const{
    if(!valid(center)||!std::isfinite(radius)||radius<=0)
        throw std::invalid_argument("Hand probe expects finite center and positive radius");
    if(!data_)return {};
    return data_->sample(actor,Query<true>{center,glm::dmat3(1.),dvec3(0),radius,.00004f+.000003f*glm::length(center)});
}
HandHit HandProbe::box(const Character& actor,vec3 center,vec3 half,glm::quat rotation)const{
    const double norm=glm::length(glm::dquat(rotation));
    if(!valid(center)||!valid(half)||glm::any(glm::lessThanEqual(half,vec3(0)))||
       !std::isfinite(norm)||std::abs(norm-1.)>.001)
        throw std::invalid_argument("Hand probe expects finite center, positive box half extents and a unit quaternion");
    if(!data_)return {};
    return data_->sample(actor,Query<false>{center,glm::dmat3(glm::normalize(glm::dquat(rotation))),half,0,
                                          .00004f+.000003f*(glm::length(center)+glm::length(half))});
}
} // namespace studio
