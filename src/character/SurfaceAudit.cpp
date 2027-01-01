#include "SurfaceAudit.hpp"
#include "SurfaceFeatures.hpp"
#include "PressureProbe.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <unordered_map>

namespace studio {
namespace {
using V=glm::dvec3;
using glm::dot;
using glm::cross;

// Double arithmetic on positions supplied as float, in metres. This only
// resolves roundoff at coincident features. It is not a collision margin.
constexpr double eps=1.e-10;
constexpr double eps2=eps*eps;
double squared(V v){return dot(v,v);}
double unit(double x){return std::clamp(x,0.,1.);}
bool finite(V p){return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z);}

struct Bounds {
    V low{std::numeric_limits<double>::infinity()},high{-std::numeric_limits<double>::infinity()};
    void add(V p){low=glm::min(low,p);high=glm::max(high,p);}
    void add(const Bounds& b){add(b.low);add(b.high);}
    double gap2(const Bounds& b) const {
        return squared(glm::max(V(0),glm::max(low-b.high,b.low-high)));
    }
    double gap2(V p) const {
        return squared(glm::max(V(0),glm::max(low-p,p-high)));
    }
};

struct Nearest {
    double distance2=std::numeric_limits<double>::infinity();
    V a{},b{};
    bool transverse{};
    void consider(V x,V y) {
        const double d=squared(x-y);
        if(d<distance2){distance2=d;a=x;b=y;}
    }
};

struct Face {
    V p[3]{},normal{};
    Bounds box;
    Face()=default;
    Face(V a,V b,V c):p{a,b,c}{
        box.add(a);box.add(b);box.add(c);
        const V n=cross(b-a,c-a);
        const double area=glm::length(n);
        if(area>0)normal=n/area;
    }
    V edge(int i) const {return p[(i+1)%3]-p[i];}
    bool containsProjection(V v) const {
        if(normal==V(0))return false;
        for(int i=0;i<3;++i){
            const auto u=edge(i);
            if(dot(cross(u,v-p[i]),normal)<-eps*glm::length(u))return false;
        }
        return true;
    }
    V project(V v) const {return v-normal*dot(v-p[0],normal);}

    // Test both directions. A proper crossing has two distinct endpoints
    // and cuts the interior of both faces. Edge support alone is a touch.
    bool cuts(const Face& plane,Nearest& best,bool& distinct) const {
        if(plane.normal==V(0))return false;
        double d[3];
        bool above=false,below=false;
        for(int i=0;i<3;++i){
            d[i]=dot(p[i]-plane.p[0],plane.normal);
            above|=d[i]>eps;
            below|=d[i]<-eps;
        }
        if(!above&&!below)return false;
        auto contact=[&](V v){
            if(!plane.containsProjection(v))return;
            if(best.distance2==0&&squared(best.a-v)>eps2)distinct=true;
            best.consider(v,v);
        };
        for(int i=0;i<3;++i){
            const double x=d[i],y=d[(i+1)%3];
            if(std::abs(x)<=eps)contact(p[i]);
            else if((x>eps&&y<-eps)||(x<-eps&&y>eps))contact(p[i]+edge(i)*(x/(x-y)));
        }
        return above&&below&&normal!=V(0);
    }
    Nearest point(V v) const {
        Nearest best;
        if(containsProjection(v))best.consider(project(v),v);
        for(int i=0;i<3;++i){
            const V e=edge(i);
            const double l=squared(e);
            best.consider(l?p[i]+e*unit(dot(v-p[i],e)/l):p[i],v);
        }
        return best;
    }
};

void edges(V p,V u,V q,V v,Nearest& best){
    const double a=squared(u),c=squared(v);
    if(c==0){
        best.consider(a?p+u*unit(dot(q-p,u)/a):p,q);
        return;
    }
    if(a==0){
        best.consider(p,q+v*unit(dot(p-q,v)/c));
        return;
    }
    const V n=cross(u,v);
    const double den=squared(n);
    double s=den>0?unit(dot(cross(q-p,v),n)/den):0.;
    double t=dot(p+s*u-q,v)/c;
    if(t<0||t>1){
        t=unit(t);
        s=unit(dot(q+t*v-p,u)/a);
    }
    best.consider(p+s*u,q+t*v);
}

Nearest pairDistance(const Face& a,const Face& b){
    Nearest best;
    bool distinct=false;
    const bool first=a.cuts(b,best,distinct);
    const bool second=b.cuts(a,best,distinct);
    if(best.distance2==0){
        best.transverse=first&&second&&distinct;
        return best;
    }
    // Coplanar overlaps, parallel offsets and collapsed triangles all have
    // a minimum on a vertex-to-face or edge-to-edge feature pair.
    for(int i=0;i<3;++i){
        if(a.containsProjection(b.p[i]))best.consider(a.project(b.p[i]),b.p[i]);
        if(b.containsProjection(a.p[i]))best.consider(a.p[i],b.project(a.p[i]));
        for(int j=0;j<3;++j)edges(a.p[i],a.edge(i),b.p[j],b.edge(j),best);
    }
    return best;
}


// The sign describes the deepest surface point, even for an open triangle
// completely inside a solid. Find that witness in box-local coordinates.
struct BoxShape {
    V center,half;
    glm::dmat3 axes;
    Bounds bounds;
    V corners[8]{};
    BoxShape(V c,V h,glm::dquat rotation):center(c),half(h),axes(glm::normalize(rotation)){
        for(int i=0;i<8;++i){
            corners[i]=V(i&1?h.x:-h.x,i&2?h.y:-h.y,i&4?h.z:-h.z);
            bounds.add(c+axes*corners[i]);
        }
    }
    V local(V v)const{return glm::transpose(axes)*(v-center);}
    double plane(int i,V p)const{
        const int k=i/2;
        return (i&1?p[k]:-p[k])-half[k];
    }
    // Inside, signed distance is the upper envelope of six affine functions.
    // Partition the triangle by its closest face. In each convex piece a
    // minimum is attained at a clipped vertex, including degenerate pieces.
    double interior(const Face& t,V& a,V& b)const{
        double best=std::numeric_limits<double>::infinity();
        // Five half-plane clips normally give at most eight vertices.
        // Even alternating signs on nearly coincident edges fit in 24.
        V poly[2][24];
        for(int i=0;i<6;++i){
            auto* points=poly[0];
            auto* tmp=poly[1];
            size_t n=3;
            std::copy_n(t.p,n,points);
            for(int j=0;j<6&&n;++j){
                if(i==j)continue;
                size_t m{};
                V last=points[n-1];
                double old=plane(i,last)-plane(j,last);
                for(size_t k=0;k<n;++k){
                    V v=points[k];
                    const double d=plane(i,v)-plane(j,v);
                    if((old<0&&d>0)||(old>0&&d<0))
                        tmp[m++]=last+(v-last)*(old/(old-d));
                    if(d>=0)tmp[m++]=v;
                    last=v;old=d;
                }
                n=m;std::swap(points,tmp);
            }
            for(size_t k=0;k<n;++k){
                const double d=plane(i,points[k]);
                if(d>=best)continue;
                best=d;a=points[k];b=a;
                b[i/2]=i&1?half[i/2]:-half[i/2];
            }
        }
        return best;
    }
    double distance(const Face& triangle,V& a,V& b)const{
        const Face t(local(triangle.p[0]),local(triangle.p[1]),local(triangle.p[2]));
        const auto lower=t.box.gap2(Bounds{-half,half});
        if(lower<=eps2){
            const auto inside=interior(t,a,b);
            if(inside<=0)return inside;
        }
        // For disjoint convex polyhedra a closest feature pair is vertex to
        // face or edge to edge. A single point or segment works as well.
        Nearest best;
        for(const auto& p:t.p)best.consider(p,glm::clamp(p,-half,half));
        if(best.distance2>lower+eps2){
            for(int i=0;i<8;++i){
                const auto& c=corners[i];
                if(t.containsProjection(c))best.consider(t.project(c),c);
                for(int step=1;step<=4;step*=2){
                    if(i&step)continue;
                    const auto dir=corners[i+step]-c;
                    for(int k=0;k<3;++k)edges(t.p[k],t.edge(k),c,dir,best);
                }
            }
        }
        a=best.a;b=best.b;
        return std::sqrt(best.distance2);
    }
};

struct Answer {
    SurfaceContact result;
    double best=std::numeric_limits<double>::infinity();
    double limit=std::numeric_limits<double>::infinity();
    // The best witness so far supplies a separating axis for nearby faces.
    // Subtract the two witness endpoints first to avoid large world offsets.
    bool separated(const Face& a,const Face& b) const {
        if(result.gap<=eps||result.triangleA==~0u)return false;
        const auto axis=result.b-result.a;
        const auto ahead=[&](V p){return dot(p-result.a,axis);};
        const auto behind=[&](V p){return dot(p-result.b,axis);};
        const auto hi=std::max({ahead(a.p[0]),ahead(a.p[1]),ahead(a.p[2])});
        const auto lo=std::min({behind(b.p[0]),behind(b.p[1]),behind(b.p[2])});
        return lo>hi+eps*result.gap;
    }
    void mesh(const Nearest& witness,uint32_t i,uint32_t j){
        if(witness.distance2<=eps2){
            ++result.intersections;
            if(witness.transverse)++result.crossings;
        }
        if(witness.distance2>=best)return;
        best=witness.distance2;
        limit=std::max(eps2,best);
        result.a=witness.a;result.b=witness.b;
        result.triangleA=i;result.triangleB=j;
        result.gap=best<=eps2?0:std::sqrt(best);
    }
    void sphere(const Nearest& witness,uint32_t i,V center,double radius){
        const double distance=std::sqrt(witness.distance2);
        if(distance<=radius+eps)++result.intersections;
        if(distance<radius-eps)++result.crossings;
        if(witness.distance2>=best)return;
        best=witness.distance2;
        limit=std::max(best,(radius+eps)*(radius+eps));
        result.a=witness.a;
        result.b=center+radius*(distance>0?(witness.a-center)/distance:V(1,0,0));
        result.triangleA=i;
        result.gap=std::abs(distance-radius)<=eps?0:distance-radius;
    }
};
}

struct SurfaceAudit::Data {
    struct Node {
        Bounds box;
        size_t begin{},end{},a{},b{};
    };
    std::vector<Node> tree;
    std::vector<uint32_t> order,source;
    std::vector<glm::uvec3> triangles;
    std::vector<V> points;
    std::vector<Face> faces;
    std::optional<Character> reference;
    size_t count{};
    bool ready{};

    Data(std::span<const glm::uvec3> topology,size_t vertices):count(vertices){
        if(topology.size()>=~0u)throw std::invalid_argument("Surface audit exceeded the triangle index range");
        std::unordered_map<uint32_t,uint32_t> slots;
        triangles.reserve(topology.size());
        for(auto face:topology){
            for(int j=0;j<3;++j){
                const auto i=face[j];
                if(i>=vertices)throw std::out_of_range("Surface audit vertex index out of range");
                auto [it,fresh]=slots.emplace(i,static_cast<uint32_t>(source.size()));
                if(fresh)source.push_back(i);
                face[j]=it->second;
            }
            triangles.push_back(face);
        }
        points.resize(source.size());
        faces.resize(triangles.size());
    }

    size_t build(size_t begin,size_t end){
        const auto id=tree.size();
        auto& node=tree.emplace_back();
        node.begin=begin;node.end=end;
        for(auto i=begin;i<end;++i)node.box.add(faces[order[i]].box);
        if(end-begin>5){
            const auto extent=node.box.high-node.box.low;
            int axis=extent.x>extent.y?0:1;
            if(extent.z>extent[axis])axis=2;
            auto center=[&](uint32_t i){
                const auto& box=faces[i].box;
                return box.low[axis]+box.high[axis];
            };
            const auto mid=begin+(end-begin)/2;
            std::nth_element(order.begin()+begin,order.begin()+mid,order.begin()+end,
                [&](uint32_t i,uint32_t j){return center(i)<center(j);});
            const auto a=build(begin,mid),b=build(mid,end);
            tree[id].a=a;tree[id].b=b;
        }
        return id;
    }

    template<class Sample> void refit(Sample sample){
        ready=false;
        for(size_t i=0;i<source.size();++i){
            points[i]=sample(source[i]);
            if(!finite(points[i]))throw std::invalid_argument("Surface audit positions must be finite");
        }
        for(size_t i=0;i<triangles.size();++i){
            const auto f=triangles[i];
            faces[i]={points[f.x],points[f.y],points[f.z]};
        }
        if(tree.empty()&&!faces.empty()){
            order.resize(faces.size());
            std::iota(order.begin(),order.end(),0u);
            build(0,order.size());
        }else{
            for(size_t i=tree.size();i-->0;){
                auto& node=tree[i];node.box={};
                if(node.a){node.box.add(tree[node.a].box);node.box.add(tree[node.b].box);}
                else for(auto j=node.begin;j<node.end;++j)node.box.add(faces[order[j]].box);
            }
        }
        ready=true;
    }

    void visit(const BoxShape& box,Answer& answer,size_t i=0)const{
        const auto& node=tree[i];
        if(node.box.gap2(box.bounds)>answer.limit)return;
        if(node.a){
            const bool first=tree[node.a].box.gap2(box.bounds)<tree[node.b].box.gap2(box.bounds);
            visit(box,answer,first?node.a:node.b);
            visit(box,answer,first?node.b:node.a);
            return;
        }
        auto& result=answer.result;
        for(size_t k=node.begin;k<node.end;++k){
            const auto id=order[k];
            const auto& t=faces[id];
            if(t.box.gap2(box.bounds)>answer.limit)continue;
            V a{},b{};
            double gap=box.distance(t,a,b);
            if(gap<=eps)++result.intersections;
            if(gap<-eps)++result.crossings;
            if(std::abs(gap)<=eps)gap=0;
            if(gap>=result.gap)continue;
            result.gap=gap;result.triangleA=id;
            result.a=box.center+box.axes*a;result.b=box.center+box.axes*b;
            const double margin=std::max(eps,gap+eps);
            answer.limit=margin*margin;
        }
    }

    void visit(const Data& other,Answer& answer,size_t i=0,size_t j=0) const {
        const auto& a=tree[i];const auto& b=other.tree[j];
        if(a.box.gap2(b.box)>answer.limit)return;
        if(!a.a&&!b.a){
            for(auto x=a.begin;x<a.end;++x)for(auto y=b.begin;y<b.end;++y){
                const auto f=order[x],g=other.order[y];
                if(faces[f].box.gap2(other.faces[g].box)>answer.limit||answer.separated(faces[f],other.faces[g]))continue;
                answer.mesh(pairDistance(faces[f],other.faces[g]),f,g);
            }
        }else if(a.a&&(!b.a||a.end-a.begin>=b.end-b.begin)){
            const bool first=tree[a.a].box.gap2(b.box)<tree[a.b].box.gap2(b.box);
            visit(other,answer,first?a.a:a.b,j);
            visit(other,answer,first?a.b:a.a,j);
        }else{
            const bool first=other.tree[b.a].box.gap2(a.box)<other.tree[b.b].box.gap2(a.box);
            visit(other,answer,i,first?b.a:b.b);
            visit(other,answer,i,first?b.b:b.a);
        }
    }

    void visit(V center,double radius,Answer& answer,size_t i=0) const {
        const auto& node=tree[i];
        if(node.box.gap2(center)>answer.limit)return;
        if(node.a){
            const bool first=tree[node.a].box.gap2(center)<tree[node.b].box.gap2(center);
            visit(center,radius,answer,first?node.a:node.b);
            visit(center,radius,answer,first?node.b:node.a);
        }else{
            for(auto j=node.begin;j<node.end;++j){
                const auto f=order[j];
                if(faces[f].box.gap2(center)<=answer.limit)answer.sphere(faces[f].point(center),f,center,radius);
            }
        }
    }
};

SurfaceAudit::SurfaceAudit()=default;
SurfaceAudit::~SurfaceAudit()=default;
SurfaceAudit::SurfaceAudit(SurfaceAudit&&) noexcept=default;
SurfaceAudit& SurfaceAudit::operator=(SurfaceAudit&&) noexcept=default;
size_t SurfaceAudit::triangleCount() const noexcept{return data_?data_->triangles.size():0;}

void SurfaceAudit::bind(const Character& character,LimbSection part,bool left){
    auto faces=character.sectionTriangles(part,left);
    auto next=std::make_unique<Data>(faces,character.vertices().size());
    // Retain the immutable geometry identity across scene unloads or asset
    // reloads. The incoming instance may be any actor sharing that asset.
    next->reference.emplace(character.instance());
    data_=std::move(next);
}
void SurfaceAudit::bind(std::span<const glm::uvec3> triangles,size_t vertexCount){
    data_=std::make_unique<Data>(triangles,vertexCount);
}
void SurfaceAudit::refit(const Character& c){
    if(!data_||!data_->reference||!c.sharesAsset(*data_->reference))
        throw std::invalid_argument("Surface audit must be bound to the current character asset");
    data_->refit([&](uint32_t i){return c.surfacePoint(i);});
}
void SurfaceAudit::refit(const Character& c,const PressureProbe& probe,const PressurePacket& packet){
    if(!packet.active()){refit(c);return;}
    if(!data_||!data_->reference||!c.sharesAsset(*data_->reference))
        throw std::invalid_argument("Pressure audit must be bound to the current character asset");
    data_->refit([&](uint32_t i){return probe.point(c,i,packet);});
}
void SurfaceAudit::refit(std::span<const glm::vec3> positions){
    if(!data_||positions.size()!=data_->count)
        throw std::invalid_argument("Surface audit positions do not match the bound vertex count");
    data_->refit([&](uint32_t i){return positions[i];});
}
SurfaceContact SurfaceAudit::query(const SurfaceAudit& other) const {
    if(!data_||!data_->ready||!other.data_||!other.data_->ready)
        throw std::logic_error("Surface audit query requires two refitted surfaces");
    Answer a;
    if(!data_->tree.empty()&&!other.data_->tree.empty())data_->visit(*other.data_,a);
    return a.result;
}
SurfaceContact SurfaceAudit::sphere(glm::dvec3 center,double radius) const {
    if(!finite(center)||!std::isfinite(radius)||radius<0)
        throw std::invalid_argument("Surface audit sphere must have finite center and nonnegative finite radius");
    if(!data_||!data_->ready)throw std::logic_error("Surface audit sphere query requires a refitted surface");
    Answer a;
    if(!data_->tree.empty())data_->visit(center,radius,a);
    return a.result;
}
SurfaceContact SurfaceAudit::box(glm::dvec3 center,glm::dvec3 halfExtents,glm::dquat rotation)const{
    const auto length=glm::length(rotation);
    if(!finite(center)||!finite(halfExtents)||glm::any(glm::lessThanEqual(halfExtents,V(0)))||
       !std::isfinite(length)||std::abs(length-1.)>.001)
        throw std::invalid_argument("Surface audit requires a finite box with positive extents and a unit quaternion");
    if(!data_||!data_->ready)throw std::logic_error("Surface audit query requires a refitted surface");
    Answer a;
    if(!data_->tree.empty())data_->visit(BoxShape(center,halfExtents,rotation),a);
    return a.result;
}
namespace surface_detail {
glm::dvec3 nearestToOrigin(V a,V b,V c){
    return Face(a,b,c).point(V(0)).a;
}
double signedBoxGap(V a,V b,V c,V half,V& point,V& box){
    return BoxShape(V(0),half,{1,0,0,0}).distance(Face(a,b,c),point,box);
}
}
} // namespace studio
