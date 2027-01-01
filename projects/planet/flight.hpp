#pragma once
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace pelagos {
using json=nlohmann::json;
using V=glm::dvec3;
using Basis=glm::dmat3;
using Frame=std::array<glm::vec4,32>;
static_assert(sizeof(Frame)==512);
constexpr double tile=8192.0;
inline double ease(double a,double b,double x){
    const double u=std::clamp((x-a)/(b-a),0.,1.);
    return u*u*(3.-2.*u);
}
inline double halton(unsigned int i,unsigned int base){
    double f=1.,x=0.;
    for(;i;i/=base){f/=base;x+=f*(i%base);}
    return x;
}
inline Basis rotate(const V& axis,double angle){
    return Basis(glm::rotate(glm::dmat4(1),angle,axis));
}
struct Pose {
    double t{},altitude{},slope{},rain{},wet{},flash{},range{},landingError{},low{},mist{},airflow{};
    V position{},local{},station{},strike{},storm{},velocity{};
    double spread{},orientation{},age{};
    int channel{};
    Basis view{},relative{},platform{};
};
struct Flight {
    using Key=std::array<double,8>;
    std::vector<Key> path;
    std::vector<Key> strikes;
    double radius,deck,separation;
    V sun,storm;
    static V vec(const json& v){return {v.at(0),v.at(1),v.at(2)};}
    explicit Flight(const json& data):
        path(data.at("route").get<std::vector<Key>>()),strikes(data.at("strikes").get<std::vector<Key>>()),radius(data.at("radius")),
        deck(data.at("deck")),separation(data.at("eyeSeparation")),sun(glm::normalize(vec(data.at("sun")))),
        storm(vec(data.at("storm"))){
        if(path.size()<2||radius<=deck||deck<=0||separation<=0)
            throw std::runtime_error("Invalid flight");
        // One light volume per burst, including its complete decay.
        double ready=0.;
        for(auto [when,x,h,z,power,spread,angle,type]:strikes){
            if(when<ready||spread<=0.||power<0.||type<0||type>3||type!=std::floor(type))
                throw std::runtime_error("Invalid or overlapping discharge");
            ready=when+1.2;
        }
        for(size_t i=1;i<path.size();++i)
            if(!(path[i][0]>path[i-1][0]))throw std::runtime_error("Non-monotone shot");
    }
    // Shape-preserving cubic Hermite interpolation. The derivatives are in
    // metres per second even at the junction between descent and touchdown.
    Key knot(double seconds)const{
        double t=std::clamp(seconds,path.front()[0],path.back()[0]);
        size_t i=0;
        while(i+2<path.size()&&path[i+1][0]<t)++i;
        auto span=[&](size_t j){return path[j+1][0]-path[j][0];};
        const auto h=span(i),u=(t-path[i][0])/h;
        Key result{t};
        for(size_t k=1;k<result.size();++k){
            auto slope=[&](size_t j){return (path[j+1][k]-path[j][k])/span(j);};
            auto tangent=[&](size_t j){
                if(!j)return slope(j);
                if(j+1==path.size())return 0.;
                auto a=slope(j-1),b=slope(j);
                if(a*b<=0)return 0.;
                const double v=span(j-1),w=span(j);
                return 3.*(v+w)/((2*w+v)/a+(w+2*v)/b);
            };
            result[k]=glm::mix(path[i][k],path[i+1][k],u*u*(3.-2.*u))+
                h*u*(1.-u)*((1.-u)*tangent(i)-u*tangent(i+1));
        }
        return result;
    }
    Pose sample(double t)const{
        Pose p{};
        p.t=t;
        const auto k=knot(t);
        const double base=radius+deck;
        const Basis tangent=rotate({0,0,1},-k[1]/base)*rotate({1,0,0},k[3]/base);
        auto direction=rotate({0,1,0},glm::radians(k[4]))*rotate({1,0,0},-glm::radians(k[5]))*
            rotate({0,0,1},glm::radians(k[6]));
        p.slope=std::tan(glm::radians(k[7])*.5);
        p.station={6.*sin(.077*t),.68*sin(.35*t),3.1*cos(.13*t)};
        auto rig=[&](double amount){
            return rotate({0,1,0},amount*.008*sin(t*.14))*rotate({1,0,0},amount*.003*cos(t*.17))*
                rotate({0,0,1},amount*.004*sin(.211*t));
        };
        p.platform=rig(1.);
        const double follow=ease(83.,108.,t);
        const V origin(0,base,0);
        const V flight=tangent*(origin+V(0,k[2],0))-origin;
        p.position=rig(follow)*flight+p.station*follow;
        p.view=rig(follow)*tangent*direction;
        const double lock=ease(108,115,t);
        p.local=glm::mix(glm::transpose(p.platform)*(p.position-p.station),V(k[1],k[2],k[3]),lock);
        if(lock>0.)p.position=p.platform*p.local+p.station;
        p.relative=glm::transpose(p.platform)*p.view;
        p.altitude=glm::length(p.position+origin)-base;
        p.range=glm::length(p.local);
        p.landingError=glm::length(p.local-V(0,1.72,0));
        // Weather time never follows the camera's changing ground speed.
        p.storm={storm.x+(t-55)*11.,storm.y+(t-55)*4.,storm.z};
        const double d=glm::length(glm::dvec2(p.position.x-p.storm.x,p.position.z-p.storm.y))/p.storm.z;
        auto shower=[&](const V& pos,double altitude){
            const auto cell=glm::dvec2(pos.x-(t-90.)*9.,pos.z-(t-90.)*3.);
            return (.53+.1*sin(.41*t+.0009*pos.z)+.048*cos(1.04*t))*
                   (1.-ease(2000.,6200.,glm::length(cell)))*(1.-ease(730,1330,altitude));
        };
        p.low=shower(p.position,p.altitude);
        p.rain=p.low+(1.-ease(.77,1.18,d))*(1.-ease(5000,7000,p.altitude));
        p.mist=(1.-ease(.91,1.67,d))*ease(2800.,5000.,p.altitude)*(1.-ease(10500.,16100.,p.altitude));
        const auto ahead=knot(t+.01);
        p.velocity=V(ahead[1]-k[1],ahead[2]-k[2],ahead[3]-k[3])*100.;
        const auto speed=glm::length(p.velocity);
        p.airflow=ease(12.,720.,speed);
        p.wet=.55+.7*shower(p.station,0.);
        for(auto [when,x,h,z,power,spread,angle,type]:strikes){
            const double dt=t-when;
            if(dt<0.||dt>=1.2)continue;
            auto pulse=[&](double start,double decay){
                const double q=dt-start;
                return q<0.?0.:std::exp(-q/decay)*ease(0.,.014,q);
            };
            const double delay=.165+.065*std::sin(when*2.35);
            p.flash=power*(pulse(0.,.088)+.48*pulse(.105,.056)+.78*pulse(delay+.095,.146));
            p.age=dt;p.spread=spread;p.orientation=angle;p.channel=int(type);
            const double east=x*1000.+(t-55)*11.,north=z*1000.+(t-55)*4.;
            const double up=std::sqrt((base+h*1000.)*(base+h*1000.)-east*east-north*north)-base;
            p.strike=V(east,up,north);
            break;
        }
        return p;
    }
    Frame encode(const Pose& p,const Pose& old,unsigned int width,unsigned int height,
                 unsigned int eyes,unsigned int index,unsigned int seed,bool first,unsigned int flags)const{
        const double aspect=double(width)/height;
        const uint32_t phase=index%32+1;
        Frame f{};
        f[0]={width,height,1./width,1./height};
        f[1]={p.slope*aspect,p.slope,.12,eyes>1?separation:0.};
        f[2]={p.t,index,(flags&1)?0.:halton(phase,2)-.5,(flags&1)?0.:halton(phase,3)-.5};
        f[3]={first?1.:0.,eyes,0,seed};
        f[4]=glm::dvec4(p.position*.001,p.altitude*.001);
        f[8]=glm::dvec4(p.local,p.range);
        f[15]=glm::dvec4(old.local,old.range);
        for(int i=0;i<3;i++){
            f[5+i]=glm::dvec4(p.view[i],0.);
            f[9+i]=glm::dvec4(p.relative[i],0.);
            f[12+i]=glm::dvec4(old.view[i],0.);
            f[16+i]=glm::dvec4(old.relative[i],0.);
        }
        f[12].w=float(old.slope*aspect);f[13].w=float(old.slope);
        f[19]=glm::dvec4((p.position-old.position)*.001,old.flash);
        f[20]=glm::dvec4(sun,p.flash);
        f[21]=glm::dvec4(p.storm*.001,p.rain);
        f[22]={radius*.001,deck*.001,p.wet,p.t-old.t};
        f[23]={flags,0,0,0};
        f[24]=glm::dvec4(p.strike*.001,p.spread);
        const auto skyKey=glm::normalize(V(sun.x,.39,sun.z));
        f[26]=glm::dvec4(skyKey,0.);
        f[27]=glm::dvec4(glm::transpose(p.platform)*skyKey,0.);
        f[29]={p.mist,p.airflow,p.low,glm::dot(p.position+V(0,radius+deck,0),sun)/(radius+deck+p.altitude)};
        const double cx=std::floor(p.position.x/tile),cz=std::floor(p.position.z/tile);
        f[28]={cx,cz,(p.position.x-cx*tile)*.001,(p.position.z-cz*tile)*.001};
        f[30]=glm::dvec4(p.velocity,p.channel);
        f[31]={std::cos(p.orientation),std::sin(p.orientation),p.age,0.};
        return f;
    }
};
}
