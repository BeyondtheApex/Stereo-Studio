#include "character/SurfaceAudit.hpp"
#include <array>
#include <algorithm>
#include <iostream>
#include <random>
#include <stdexcept>

using studio::SurfaceAudit;
using V=glm::dvec3;
using F=glm::vec3;
using Q=glm::dquat;
using Triangle=std::array<F,3>;
using T=glm::uvec3;

namespace {
void check(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
constexpr std::array<T,1> face{T(0,1,2)};
constexpr std::array<T,12> cube{
    T(0,1,2),T(1,3,2),T(4,5,6),T(5,7,6),T(0,1,4),T(1,4,5),
    T(2,3,6),T(3,6,7),T(0,2,4),T(2,4,6),T(1,3,5),T(3,5,7)};

double signedPoint(V p,V h){
    V g=glm::abs(p)-h;
    return glm::length(glm::max(g,V(0)))+std::min(0.,std::max({g.x,g.y,g.z}));
}

// Independent interior oracle. For an inset box, SAT checks its three face
// axes, the triangle plane, and the nine pairs of non-parallel edges.
bool overlaps(std::array<V,3> p,V h){
    auto separate=[&](V n){
        double r=dot(glm::abs(n),h);
        double a=dot(p[0],n),b=dot(p[1],n),c=dot(p[2],n);
        return std::min({a,b,c})>r+1.e-12||std::max({a,b,c})< -r-1.e-12;
    };
    if(separate(cross(p[1]-p[0],p[2]-p[0])))return false;
    for(int k=0;k<3;++k){
        V axis(0);axis[k]=1;
        if(separate(axis))return false;
        for(int i=0;i<3;++i)if(separate(cross(p[(i+1)%3]-p[i],axis)))return false;
    }
    return true;
}

void basic(){
    SurfaceAudit s;s.bind(face,3);
    auto expect=[&](Triangle p,double gap){
        s.refit(p);
        auto m=s.box(V(0),V(1));
        check(std::abs(m.gap-gap)<1.e-8,"bad analytic box distance");
        check(m.crossings==(gap<0)&&m.intersections==(gap<=0),"incorrect contact classification");
        check(std::abs(signedPoint(m.b,V(1)))<1.e-9,"witness not on box");
        check(std::abs(glm::distance(m.a,m.b)-std::abs(gap))<1.e-8,"wrong gap witness");
    };
    expect({F(-3,-3,0),F(3,-3,0),F(0,4,0)},-1);
    expect({F(-3,-3,.5),F(3,-3,.5),F(0,4,.5)},-.5);
    expect({F(-3,-3,1),F(3,-3,1),F(0,4,1)},0);
    expect({F(-3,-3,2),F(3,-3,2),F(0,4,2)},1);
    expect({F(2,3,4),F(2,3,4),F(2,3,4)},std::sqrt(14.));
    expect({F(-2,.125,.125),F(3,.125,.125),F(3,.125,.125)},-.875);
    expect({F(.25),F(.25),F(.25)},-.75);
    expect({F(-2,1,1),F(2,1,1),F(2,2,1)},0);
    bool rejected=false;
    try{(void)s.box(V(0),V(0));}catch(const std::invalid_argument&){rejected=true;}
    check(rejected,"accepted collapsed volume");
    rejected=false;
    try{(void)s.box(V(0),V(1),Q(0,0,0,0));}catch(const std::invalid_argument&){rejected=true;}
    check(rejected,"accepted invalid orientation");
}

void randomCases(){
    std::mt19937 rng(529831);
    std::uniform_real_distribution<double> unit(-1,1);
    auto point=[&]{return V(unit(rng),unit(rng),unit(rng));};
    SurfaceAudit bank,single,boundary;
    single.bind(face,3);boundary.bind(cube,8);
    std::array<T,15> triangles;
    std::array<F,45> vertices;
    for(uint32_t i=0;i<triangles.size();++i)triangles[i]=T(3*i,3*i+1,3*i+2);
    bank.bind(triangles,vertices.size());
    int penetrations=0,exterior=0;
    for(int test=0;test<360;++test){
        V origin=point()*2.,h=glm::abs(point())*.7+.028;
        Q q=glm::normalize(Q(unit(rng),unit(rng),unit(rng),unit(rng)));
        std::array<F,8> corners;
        for(int i=0;i<8;++i)corners[i]=F(origin+q*V(i&1?h.x:-h.x,i&2?h.y:-h.y,i&4?h.z:-h.z));
        boundary.refit(corners);
        uint64_t touched=0,inside=0;
        double best=1.e10;
        for(size_t i=0;i<triangles.size();++i){
            Triangle p;
            std::array<V,3> local;
            for(int j=0;j<3;++j){
                p[j]=F(origin+point()*1.65);
                if(j==2&&i%7==0)p[j]=p[0];
                vertices[3*i+j]=p[j];
                local[j]=glm::conjugate(q)*(V(p[j])-origin);
            }
            single.refit(p);
            auto result=single.box(origin,h,q);
            check(std::abs(signedPoint(glm::conjugate(q)*(result.b-origin),h))<2.e-9,"witness escaped box surface");
            check(std::abs(signedPoint(glm::conjugate(q)*(result.a-origin),h)-result.gap)<1.e-8,"incorrect witness distance");
            check(single.sphere(result.a,0.).gap<2.e-8,"witness escaped triangle");
            if(overlaps(local,h)){
                ++penetrations;
                double lo=0,hi=std::min({h.x,h.y,h.z});
                for(int j=0;j<42;++j){
                    auto mid=(lo+hi)*.5;
                    if(overlaps(local,h-mid))lo=mid;
                    else hi=mid;
                }
                check(std::abs(result.gap+lo)<1.e-7,"SAT depth mismatch");
            }else{
                ++exterior;
                check(std::abs(result.gap-single.query(boundary).gap)<1.e-6,"box boundary mismatch");
            }
            touched+=result.intersections;inside+=result.crossings;
            best=std::min(best,result.gap);
        }
        bank.refit(vertices);
        auto r=bank.box(origin,h,q);
        check(r.crossings==inside&&r.intersections==touched&&std::abs(r.gap-best)<1.e-8,"incorrect BVH traversal");
    }
    std::cout<<"Box queries interior="<<penetrations<<" exterior="<<exterior<<'\n';
    check(penetrations>500&&exterior>500,"insufficient sampling");
}
}
int main(){basic();randomCases();}
