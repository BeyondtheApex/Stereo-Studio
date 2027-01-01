#pragma once
#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace studio::audit {
// Area of a triangle inside a sphere in the same length units as the inputs.
// Coordinates are relative to the sphere's centre. This is an offline
// measurement of the skin, so neither winding nor the camera affect it.
inline double areaInsideSphere(glm::dvec3 a,glm::dvec3 b,glm::dvec3 c,double radius){
    using V=glm::dvec3;
    const double r2=radius*radius;
    const auto n=glm::cross(b-a,c-a);
    const double twice=glm::length(n);
    if(twice<1e-24||radius<=0)return 0;
    if(std::max({glm::dot(a,a),glm::dot(b,b),glm::dot(c,c)})<=r2)return .5*twice;
    const auto axis=n/twice;
    const double h=glm::dot(a,axis);
    const double disk2=r2-h*h;
    if(disk2<=0)return 0;
    const auto center=axis*h;
    auto edge=[&](V u,V v){
        const auto d=v-u;
        const double dd=glm::dot(d,d);
        if(dd<1e-28)return 0.;
        // Split at any circle crossings. On each inner interval integrate the
        // straight edge. Outside it the corresponding arc closes the boundary.
        std::array<double,4> split{};
        int end=1;
        const double t=-glm::dot(u,d)/dd;
        const V nearest=u+t*d;
        const double remainder=disk2-glm::dot(nearest,nearest);
        if(remainder>0){
            const double width=std::sqrt(remainder/dd);
            if(t-width>0&&t-width<1)split[end++]=t-width;
            if(t+width>0&&t+width<1)split[end++]=t+width;
        }
        split[end]=1;
        double sum=0;
        V p=u;
        for(int i=1;i<=end;++i){
            const V q=i==end?v:u+split[i]*d;
            const V mid=(p+q)*.5;
            const double det=glm::dot(axis,glm::cross(p,q));
            sum+=glm::dot(mid,mid)<disk2?det:disk2*std::atan2(det,glm::dot(p,q));
            p=q;
        }
        return sum;
    };
    a-=center;b-=center;c-=center;
    return .5*std::clamp(edge(a,b)+edge(b,c)+edge(c,a),0.,twice);
}
}
