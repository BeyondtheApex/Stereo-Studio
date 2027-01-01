#pragma once
#include "ContactObject.hpp"
#include "HandProbe.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace studio {

// Scratch for one hand in one animation sample. The pose owner resolves IK
// between steps. Both palms can therefore be updated on the same trunk.
struct SurfaceFit {
    static constexpr int maxSteps=8;
    glm::vec3 origin{},approach{},shift{};
    float desired{},limit{},tolerance{},thickness{};

    bool opposed{};
    glm::vec3 previous{};
    float priorGap{};
    glm::vec3 priorShift{};

    void begin(const ContactObject& object,glm::vec3 palm,glm::quat hand,glm::vec3 request,
               float initialGap,float gap,float travel,float weight){
        opposed=false;
        priorGap=-std::numeric_limits<float>::infinity();
        origin=request;
        shift={};
        // Apply the fade once. Blending again after every iteration would
        // converge to full weight, independent of the actor's approach.
        desired=initialGap+weight*std::clamp(gap-initialGap,-travel,travel);
        limit=weight*travel;
        tolerance=std::clamp(gap*.4f,.00001f,.000015f);
        approach=hand*glm::vec3(0,0,-1);
        thickness=0;
        if(object.radius>0)return;
        const auto inv=glm::conjugate(object.rotation);
        const auto local=inv*(palm-object.position);
        const auto half=object.half;
        const auto outside=local-glm::clamp(local,-half,half);
        const auto face=inv*approach;
        auto ray=glm::dot(outside,outside)>1.e-12f?glm::normalize(outside):face;
        thickness=std::min({half.x,half.y,half.z});
        // At a foil-thin edge the nearest face can flip before the hand has
        // left the solid. Bias only a thin axis facing the palm. Use the
        // local frame so the choice survives rotation and axis permutation.
        if(thickness<.009f){
            glm::vec3 normal(0);
            for(int i=0;i<3;++i){
                const float thin=1.f-glm::smoothstep(.003f,.009f,half[i]);
                const float align=glm::smoothstep(.62f,.88f,std::abs(face[i]));
                const float sameSide=glm::smoothstep(0.f,.15f,ray[i]*face[i]);
                normal[i]=std::copysign(thin*align*sameSide,face[i]);
            }
            const float mix=.75f*std::min(1.f,glm::length(normal));
            if(mix>0)ray=glm::normalize(glm::mix(ray,glm::normalize(normal),mix));
        }
        approach=object.rotation*ray;
    }
    // Start a second correction pass only after the wrist has settled and
    // new finger poses have been applied. Preserve the original displacement
    // budget and target gap. Boxes retain their original exit direction.
    void retighten(){
        opposed=thickness==0;
        previous={};
        priorGap=-std::numeric_limits<float>::infinity();
    }
    bool update(const HandHit& hit,int pass){
        float delta=desired-hit.gap;
        if(!std::isfinite(delta)||std::abs(delta)<=tolerance)return false;
        auto n=hit.normal;
        const auto slope=glm::dot(n,approach);
        const bool finish=pass>=5&&hit.gap>-.0012f&&std::abs(delta)<.0025f;
        if(opposed){
            // For a wrapped sphere, one pad may already be past the equator.
            // Two successive opposing contacts need a direction that increases
            // both gaps. Retain only the normal from this pass, never a frame.
            if(delta>0&&glm::dot(hit.normal,previous)<0){
                const auto sum=hit.normal+previous;
                if(glm::dot(sum,sum)>.16f*.16f){
                    n=glm::normalize(sum);
                    delta/=std::max(.22f,glm::dot(n,hit.normal));
                }
            }
            previous=hit.normal;
        }else if(!finish&&thickness>0&&hit.gap<0&&delta>0&&slope<.1f){
            // The deepest point may be equidistant from opposite faces.
            // Keep the original palm's exit side across those ties.
            n=approach;
            // At a shallow edge the nearest face can be orthogonal to
            // the hand's approach. Fade out the escape step, never the
            // choice of side, as penetration tends to zero.
            const float escape=.0035f*glm::smoothstep(0.f,.00025f,-hit.gap);
            delta=std::max(escape,delta/.42f);
        }else if(!finish&&slope>.05f){
            // Equidistant pads would push the palm in opposite directions.
            // Stay on the original line, using the distance derivative along it.
            n=approach;
            delta/=std::max(.35f,slope);
            if(thickness>0&&hit.gap<=-.97f*thickness&&delta>0)
                delta=std::max(delta,.0055f);
        }
        auto next=shift+std::clamp(delta,-.019f,.019f)*n;
        // At an edge a penetrating triangle can be equally deep on two
        // faces. Their individual normals give very different derivatives.
        // If the last step crossed the requested surface and this face is
        // nearly tangent to the approach, interpolate inside that bracket.
        if(thickness>0&&hit.gap<0&&desired>hit.gap&&priorGap>desired&&slope<.35f)
            next=glm::mix(shift,priorShift,(desired-hit.gap)/(priorGap-hit.gap));
        priorGap=hit.gap;
        priorShift=shift;
        if(const float length=glm::length(next);length>limit)next*=limit/length;
        if(glm::distance(next,shift)<=1.e-6f)return false;
        shift=next;
        return true;
    }
    glm::vec3 target()const{return origin+shift;}
};
}
