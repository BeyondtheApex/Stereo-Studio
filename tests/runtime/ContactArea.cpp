#include "runtime/ContactArea.hpp"
#include <glm/gtc/quaternion.hpp>
#include <cstdio>
#include <numbers>
#include <stdexcept>
#include <random>

int main(){
    using studio::audit::areaInsideSphere;
    using V=glm::dvec3;
    constexpr double pi=std::numbers::pi;
    auto check=[](double observed,double expected){
        if(!std::isfinite(observed)||std::abs(observed-expected)>1e-9){
            std::printf("expected %.12g measured %.12g\n",expected,observed);
            throw std::logic_error("Incorrect sphere intersection area");
        }
    };
    // Quarter disk, reversed winding, inside, outside, coplanar tangent,
    // tangent plane, degenerate, offset disk and a circular segment.
    check(areaInsideSphere({},V(0,2,0),V(2,0,0),1),pi/4);
    check(areaInsideSphere({},V(2,0,0),V(0,2,0),1),pi/4);
    check(areaInsideSphere({},V(1,0,0),V(0,1,0),2),.5);
    check(areaInsideSphere(V(3,0,0),V(2,1,0),V(4,1,0),1),0);
    check(areaInsideSphere(V(1,-2,0),V(1,2,0),V(3,0,0),1),0);
    check(areaInsideSphere(V(-4,-4,1),V(4,-4,1),V(0,4,1),1),0);
    check(areaInsideSphere({},V(2,0,0),V(-2,0,0),1),0);
    check(areaInsideSphere(V(-4,-4,.6),V(4,-4,.6),V(0,4,.6),1),.64*pi);
    check(areaInsideSphere(V(.5,-2,0),V(.5,2,0),V(3,0,0),1),pi/3-std::sqrt(3.)/4);
    std::mt19937 generator(270012);
    std::uniform_real_distribution<double> uniform(-2,2);
    auto point=[&]{return V(uniform(generator),uniform(generator),uniform(generator));};
    for(int i=0;i<5000;++i){
        const auto a=point(),b=point(),c=point();
        auto r=glm::angleAxis(uniform(generator),glm::normalize(point()));
        double radius=std::abs(uniform(generator));
        double measured=areaInsideSphere(a,b,c,radius);
        check(measured,areaInsideSphere(r*b,r*a,r*c,radius));
        V m=(a+b+c)/3.;
        check(measured,areaInsideSphere(a,b,m,radius)+areaInsideSphere(b,c,m,radius)+areaInsideSphere(c,a,m,radius));
        if(measured<0||measured>areaInsideSphere(a,b,c,radius+.05)+1e-9)throw std::logic_error("Non-monotone area");
    }
    std::puts("Sphere surface area checks passed");
}
