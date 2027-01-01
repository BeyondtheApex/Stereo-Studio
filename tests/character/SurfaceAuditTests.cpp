#include "character/SurfaceAudit.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <random>
#include <stdexcept>

namespace {
using studio::Character;
using studio::LimbSection;
using studio::SurfaceAudit;
using studio::SurfaceContact;
using V=glm::vec3;
using D=glm::dvec3;
using I=glm::uvec3;
using Face=std::array<V,3>;
constexpr std::array<I,1> first={I(0,1,2)};

void check(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
template<class Callback> void rejects(Callback fn){
    try{fn();}catch(const std::logic_error&){return;}
    throw std::runtime_error("expected input rejection");
}
void close(double actual,double expected,double tolerance=1.e-9){
    if(std::abs(actual-expected)<=tolerance)return;
    std::cerr<<"expected "<<expected<<" actual "<<actual<<'\n';
    throw std::runtime_error("wrong surface distance");
}
SurfaceAudit surface(const Face& points){
    SurfaceAudit s;s.bind(first,3);s.refit(points);return s;
}
void validate(const SurfaceContact& c,double expected,unsigned hits,unsigned crossings){
    close(c.gap,expected);
    close(glm::distance(c.a,c.b),std::abs(expected));
    check(c.intersections==hits&&c.crossings==crossings,"unexpected contact counts");
    check(c.triangleA==0,"wrong first triangle");
}

void analytic(){
    const Face base={V(0,0,0),V(2,0,0),V(0,2,0)};
    auto a=surface(base);
    auto pair=[&](Face b,double gap,unsigned hits,unsigned crossing){
        const auto other=surface(b);
        validate(a.query(other),gap,hits,crossing);
        validate(other.query(a),gap,hits,crossing);
    };
    // All permutations of both faces include opposite winding, the same
    // triangle rotated and an axis-aligned intersection through both faces.
    std::array<int,3> p{0,1,2},q{0,1,2};
    const Face pierce={V(.5f,.25f,-1),V(.5f,1,1),V(.5f,.25f,1)};
    do{
        Face x={base[p[0]],base[p[1]],base[p[2]]};
        auto f=surface(x);
        do{
            auto g=surface({pierce[q[0]],pierce[q[1]],pierce[q[2]]});
            auto h=surface({base[q[0]],base[q[1]],base[q[2]]});
            validate(f.query(g),0,1,1);
            validate(f.query(h),0,1,0);
        }while(std::next_permutation(q.begin(),q.end()));
    }while(std::next_permutation(p.begin(),p.end()));
    pair({V(.25f,.25f,1),V(.25f,1,1),V(1,.25f,1)},1,0,0);
    pair({V(-1,.5f,0),V(.5f,-1,0),V(2,2,0)},0,1,0); // coplanar edge crossings
    pair({V(0,0,0),V(2,0,0),V(1,0,2)},0,1,0); // common edge
    pair({V(0,0,0),V(-1,0,-1),V(-1,0,1)},0,1,0); // vertex contact
    pair({V(1,1,0),V(2,2,-1),V(2,2,1)},0,1,0); // one shared endpoint
    pair({V(2,2,0),V(3,2,0),V(2,3,0)},std::sqrt(2.),0,0);
    pair({V(3,0,1),V(3,2,1),V(3,0,2)},std::sqrt(2.),0,0);
    pair({V(.25f,.25f,-1),V(.25f,.25f,1),V(.25f,.25f,0)},0,1,0);
    pair({V(.5f,.5f,.25f),V(.5f,.5f,.25f),V(.5f,.5f,.25f)},.25,0,0);
    pair({V(.75f,.75f,0),V(.75f,.75f,0),V(.75f,.75f,0)},0,1,0);
    const auto line=surface({V(0,0,0),V(1,0,0),V(2,0,0)});
    const auto vertical=surface({V(1,-2,.5f),V(1,3,.5f),V(1,2,.5f)});
    const auto parallel=surface({V(.5f,1,0),V(.625f,1,0),V(.75f,1,0)});
    validate(line.query(vertical),.5,0,0);
    validate(line.query(parallel),1,0,0);
    const auto origin=surface({V(0),V(0),V(0)});
    const auto point=surface({V(1),V(1),V(1)});
    validate(origin.query(point),std::sqrt(3.),0,0);
    validate(point.query(point),0,1,0);
    validate(point.sphere(D(1),.25),-.25,1,1);
    validate(line.sphere(D(1.5,0,1),.5),.5,0,0);
    validate(a.sphere(D(.25,.25,1),.5),.5,0,0);
    validate(a.sphere(D(.25,.25,1),1),0,1,0);
    validate(a.sphere(D(.25,.25,1),1.25),-.25,1,1);
    validate(a.sphere(D(2,2,0),1),std::sqrt(2.)-1,0,0);
    validate(a.sphere(D(0),0),0,1,0);
    validate(a.sphere(D(0),5),-5,1,1);
    check(a.sphere(D(0),5).triangleB==~0u,"sphere should not report a second triangle ID");
}

void lifecycle(){
    SurfaceAudit a;
    rejects([&]{a.query(a);});rejects([&]{a.sphere(D(0),1);});
    rejects([&]{a.bind(first,2);});
    a.bind(first,3);
    rejects([&]{a.query(a);});
    Face p={V(0),V(1),V(2)};
    rejects([&]{a.refit(std::span(p).first(2));});
    a.refit(p);
    rejects([&]{a.sphere(D(0),-1);});
    rejects([&]{a.sphere(D(NAN,0,0),1);});
    rejects([&]{a.sphere(D(0),INFINITY);});
    p[0].x=NAN;
    rejects([&]{a.refit(p);});rejects([&]{a.query(a);});
    a.bind({},0);
    a.refit(std::span<const V>{});
    check(a.triangleCount()==0&&std::isinf(a.query(a).gap)&&std::isinf(a.sphere(D(0),1).gap),"empty patch");
}

// Compare a refitted BVH against an exhaustive pair loop over individually
// bound triangles. Refit scrambles the original spatial partition each time.
void exhaustive(){
    constexpr int n=19;
    std::array<I,n> indices;
    for(unsigned i=0;i<n;i++)indices[i]=I(3*i,3*i+1,3*i+2);
    std::mt19937 random(54217);
    auto unit=[&]{return std::uniform_real_distribution<float>(-1,1)(random);};
    auto sample=[&](){return V(unit(),unit(),unit());};
    std::array<SurfaceAudit,n> single[2];
    SurfaceAudit batch[2];
    for(auto& b:batch)b.bind(indices,3*n);
    for(int iter=0;iter<12;++iter){
        for(int s=0;s<2;++s){
            std::array<V,3*n> points;
            for(int j=0;j<n;++j){
                const V origin=sample()*(iter%2?.375f:2.f);
                for(int k=0;k<3;++k)points[3*j+k]=origin+sample()*.55f;
                single[s][j]=surface({points[3*j],points[3*j+1],points[3*j+2]});
            }
            batch[s].refit(points);
        }
        auto compare=[](SurfaceContact got,auto visit){
            SurfaceContact all;
            visit([&](SurfaceContact c){
                all.gap=std::min(c.gap,all.gap);
                all.intersections+=c.intersections;
                all.crossings+=c.crossings;
            });
            close(got.gap,all.gap);
            check(got.intersections==all.intersections&&got.crossings==all.crossings,"BVH pruned a contact");
        };
        compare(batch[0].query(batch[1]),[&](auto take){
            for(auto& a:single[0])for(auto& b:single[1])take(a.query(b));
        });
        auto center=D(sample());double r=iter%2?.75:.15;
        compare(batch[1].sphere(center,r),[&](auto take){
            for(auto& a:single[1])take(a.sphere(center,r));
        });
    }
}

void avatar(const std::filesystem::path& dir){
    Character c;
    c.load(dir/"studio.glb");
    auto actor=c.instance();
    SurfaceAudit hand,opp,leg;
    hand.bind(c,LimbSection::Hand,false);
    opp.bind(c,LimbSection::Hand,true);
    leg.bind(c,LimbSection::WholeLeg,false);
    check(hand.triangleCount()>100&&leg.triangleCount()>100,"empty character sections");
    auto triangles=c.handTriangles(false);
    SurfaceAudit mesh;
    mesh.bind(triangles,c.vertices().size());
    std::vector<V> world(c.vertices().size());
    for(float phase:{0.f,.4f,.8f,1.f}){
        studio::CharacterPose pose;
        pose.time=phase;
        pose.rightTarget={-.33f,1.15f,.37f};
        pose.rightWeight=phase;
        pose.rightGrip=phase*.6f;
        actor.update(pose);
        hand.refit(actor);opp.refit(actor);leg.refit(actor);
        for(auto tri:triangles)for(int i=0;i<3;++i)world[tri[i]]=actor.surfacePoint(tri[i]);
        mesh.refit(world);
        auto result=hand.query(leg),raw=mesh.query(leg);
        close(result.gap,raw.gap);
        close(result.gap,glm::distance(result.a,result.b));
        close(result.gap,leg.query(hand).gap);
        check(result.intersections==raw.intersections,"character refit differs from direct vertex refit");
        auto other=hand.query(opp);
        check(other.gap>.1&&other.crossings==0,"unexpected hand collision");
        const D ball=actor.rightHand();
        auto touch=hand.sphere(ball,.045);
        check(touch.gap<0&&touch.intersections>=touch.crossings&&touch.crossings>0,"palm sphere penetration");
        close(glm::distance(touch.b,ball),.045);
        close(touch.gap,mesh.sphere(ball,.045).gap);
    }
    std::cout<<"hand_faces="<<hand.triangleCount()<<" leg_faces="<<leg.triangleCount()<<'\n';
    c.load(dir/"companion.glb");
    rejects([&]{hand.refit(c);});
    hand.bind(c,LimbSection::Hand,true);hand.refit(c);
    check(std::isfinite(hand.sphere(D(0),.01).gap),"second character did not bind");
}
}
int main(int argc,char** argv)try{
    analytic();lifecycle();exhaustive();
    check(argc==2,"pass asset directory");avatar(argv[1]);
    std::cout<<"Surface audit geometry, winding, degeneracy, sphere, refit, exhaustive BVH and actor tests passed\n";
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';return 1;
}
