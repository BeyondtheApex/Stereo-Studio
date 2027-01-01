#pragma once
#include "flight.hpp"
#include <cstdint>

namespace pelagos {
// A common protective window in front of both eyes. All distances are
// fractions of its visible height. Velocities are in the same units per s.
struct FilmSample {glm::vec4 centre,flow;};
using FilmFrame=std::array<FilmSample,2048>;
static_assert(sizeof(FilmFrame)==2048*32);

class WindowFilm {
    using P=glm::vec2;
    struct Drop {
        P pos,velocity,anchor;
        float radius,seed,age,lifetime;
    };
    struct Trace {P a,b;float radius,age;};
    std::vector<Drop> beads;
    std::vector<Trace> tracks;
    std::vector<int> heads;
    std::array<int,1200> next{};
    FilmFrame output{};
    static constexpr float dt=1.f/120.f;
    static constexpr float cell=.064f;
    static constexpr float trackLife=.44f;
    float halfWidth,carry=0;
    int columns,rows,tick=0;
    uint32_t state;
    float random(){
        state^=state<<13;state^=state>>17;state^=state<<5;
        return float(state>>8)*(1.f/16777216.f);
    }
    void impact(float wind){
        P p((random()*2.f-1.f)*(halfWidth+.025f),random()*1.07f-.55f);
        if(glm::dot(p,p)<.072f&&random()<.46f)return;
        const float size=random();
        const float r=.00145f+.016f*size*size*size;
        const P speed=P(-.034f,.052f)+wind*(p*.51f-P(.041f,.18f));
        beads.push_back({p,speed,p,r,random(),0.f,1.7f+random()*3.2f});
        // Satellite beads around a fresh impact. They can be collected
        // by another runner, including the parent on its way down.
        if(r<.009f)return;
        const int count=int(1.f+random()*4.f);
        for(int i=0;i<count&&beads.size()<next.size();++i){
            const float a=6.2831853f*random();
            const P v(std::cos(a),std::sin(a));
            const P q=p+r*(1.32f+random()*1.9f)*v;
            beads.push_back({q,speed+.11f*v,q,r*(.085f+.14f*random()),random(),0.f,.57f+random()});
        }
    }
    void trail(Drop& d){
        const P delta=d.pos-d.anchor;
        if(d.radius>.007f&&glm::dot(delta,delta)>.000003f&&tracks.size()<2200)
            tracks.push_back({d.anchor,d.pos,d.radius*.31f,0.f});
        d.anchor=d.pos;
    }
    // Insert heads into cells wider than the largest diameter. A merger
    // conserves liquid volume and linear momentum. The radius limit models
    // a large sheet draining off the glass.
    void coalesce(){
        std::fill(heads.begin(),heads.end(),-1);
        auto volume=[](float r){return r*r*r;};
        for(int i=0;i<int(beads.size());++i){
            auto& d=beads[i];
            const int x=std::clamp(1+int((d.pos.x+halfWidth+.06f)/cell),1,columns-2);
            const int y=std::clamp(1+int((d.pos.y+.56f)/cell),1,rows-2);
            const int bin=y*columns+x;
            for(int k=-1;k<=1&&d.radius>0.f;++k)for(int l=-1;l<=1&&d.radius>0.f;++l){
                for(int j=heads[bin+k*columns+l];j>=0;j=next[j]){
                    auto& other=beads[j];
                    const P gap=other.pos-d.pos;
                    const float reach=.94f*(d.radius+other.radius);
                    if(glm::dot(gap,gap)>reach*reach)continue;
                    const float a=volume(other.radius),b=volume(d.radius);
                    const float fraction=b/(a+b);
                    trail(d);
                    if(fraction>.16f)trail(other);
                    other.pos+=fraction*(d.pos-other.pos);
                    other.velocity+=fraction*(d.velocity-other.velocity);
                    if(fraction>.16f){
                        other.anchor=other.pos;
                        other.age=.036f;
                    }
                    other.lifetime=std::max(other.lifetime,d.lifetime);
                    other.radius=std::min(.029f,std::cbrt(a+b));
                    d.radius=0.f;
                    break;
                }
            }
            if(d.radius>0.f){next[i]=heads[bin];heads[bin]=i;}
        }
        std::erase_if(beads,[](const Drop& d){return d.radius==0.f;});
    }
    void advance(const Pose& pose){
        const float wind=float(pose.airflow);
        const float intensity=float(std::clamp(.74*pose.mist+pose.rain,0.,1.));
        const float t=float(pose.t);
        for(auto& s:tracks)s.age+=dt;
        std::erase_if(tracks,[](const Trace& s){return s.age>=trackLife;});
        carry+=dt*intensity*(218.f+442.f*wind)*halfWidth*1.125f;
        while(carry>=1.f){
            carry-=1.f;
            if(beads.size()<next.size())impact(wind);
        }
        if(beads.empty())return;
        for(auto& d:beads){
            d.age+=dt;
            d.lifetime-=dt*(1.f+.65f*wind);
            // Contact-line pinning keeps small beads stationary. Larger
            // beads depin intermittently and respond to gravity and drag.
            const float rough=std::sin(d.seed*48.f+23.f*d.pos.x+37.f*d.pos.y+1.7f*t);
            const float pin=.0084f+.0023f*rough-.0041f*wind;
            const float mobile=float(ease(pin,pin+.006f,d.radius));
            const float path=std::sin(54.f*d.pos.y+d.seed*72.f+.82f*t);
            const P gravity(-.033f+.035f*path,.13f+.21f*d.seed);
            const P shear=d.pos*1.66f+P(-.093f+.073f*path,-.31f);
            const P terminal=mobile*((1.f-wind)*gravity+wind*shear);
            d.velocity+=(terminal-d.velocity)*(dt*(25.f-16.f*mobile));
            d.pos+=dt*d.velocity;
            const float travel=glm::length(d.velocity)*dt;
            d.radius*=std::exp(-travel*(.8f+wind*.46f));
            const P segment=d.pos-d.anchor;
            if(glm::dot(segment,segment)>.00049f)trail(d);
        }
        std::erase_if(beads,[&](const Drop& d){
            return d.lifetime<=0.f||d.radius<.00065f||
                   std::abs(d.pos.x)>halfWidth+.055f||std::abs(d.pos.y)>.555f;
        });
        coalesce();
    }
public:
    WindowFilm(unsigned width,unsigned height,uint32_t seed):
        halfWidth(.5f*float(width)/float(height)),
        columns(4+int((2.f*halfWidth+.12f)/cell)),rows(4+int(1.12f/cell)),
        state(seed?seed:1u){
        heads.resize(columns*rows);
        beads.reserve(next.size());tracks.reserve(2200);
    }
    const FilmFrame& sample(const Flight& flight,double seconds){
        // Replay and sparse timestamp requests use the same fixed steps.
        const int goal=int(std::floor(std::clamp(seconds,0.,120.)*120.+1.e-7));
        while(tick<goal)advance(flight.sample(double(++tick)/120.));
        size_t n=0;
        for(auto& d:beads){
            const float r=d.radius*float(ease(0.,.48,d.lifetime))*
                          (.41f+.59f*float(ease(0.,.035,d.age)));
            output[n++]={glm::vec4(d.pos,r,d.seed),glm::vec4(d.velocity,d.age,1.f)};
        }
        // Negative age denotes a trail capsule. Store its endpoints as
        // midpoint and displacement to keep the two records the same size.
        auto writeTrail=[&](P a,P b,float radius,float age){
            if(n>=output.size()||glm::length(b-a)<.001f)return;
            const float life=1.f-age/trackLife;
            output[n++]={glm::vec4(.5f*(a+b),radius*(.45f+.55f*life),0.f),
                         glm::vec4(b-a,-1.f,.33f*life*life)};
        };
        for(auto& d:beads)if(d.radius>.007f)writeTrail(d.anchor,d.pos,.31f*d.radius,0.f);
        for(auto i=tracks.rbegin();i!=tracks.rend()&&n<output.size();++i)
            writeTrail(i->a,i->b,i->radius,i->age);
        std::fill(output.begin()+n,output.end(),FilmSample{glm::vec4(0.f),glm::vec4(0.f)});
        return output;
    }
};
}
