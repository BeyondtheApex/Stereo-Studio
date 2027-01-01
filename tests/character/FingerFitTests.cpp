#include "Score.hpp"
#include "character/FingerFit.hpp"
#include "character/SurfaceAudit.hpp"
#include "character/SurfaceFit.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace studio;
using glm::vec3;
using glm::quat;
using Json=nlohmann::json;
void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
template<class F> void invalid(F&& call){
    try{call();}catch(const std::invalid_argument&){return;}
    throw std::runtime_error("invalid finger fit argument accepted");
}
bool same(const ThumbPose& a,const ThumbPose& b){
    return a.weight==b.weight&&a.rotation==b.rotation&&a.flexion==b.flexion;
}
bool both(const CharacterPose& a,const CharacterPose& b){
    return same(a.leftThumb,b.leftThumb)&&same(a.rightThumb,b.rightThumb)&&
           a.rightFingers==b.rightFingers&&a.leftFingers==b.leftFingers;
}
void otherPose(const CharacterPose& a,const CharacterPose& b,bool left){
    check((left?a.rightFingers==b.rightFingers&&same(a.rightThumb,b.rightThumb):
                a.leftFingers==b.leftFingers&&same(a.leftThumb,b.leftThumb)),"opposite hand changed");
    check(a.leftWeight==b.leftWeight&&a.rightWeight==b.rightWeight&&a.time==b.time&&a.feet==b.feet&&
          a.leftGrip==b.leftGrip&&a.rightGrip==b.rightGrip&&a.leftTarget==b.leftTarget&&a.rightTarget==b.rightTarget&&
          a.leftRotation==b.leftRotation&&a.rightRotation==b.rightRotation&&
          a.leftRotationWeight==b.leftRotationWeight&&a.rightRotationWeight==b.rightRotationWeight,
          "pose changed outside automatic digit controls");
}
void protect(Character& asset,Character& other,bool left){
    auto actor=asset.instance();
    Animation plain;
    FingerFit fit;
    CharacterPose p{};
    p.feet={.78f,.13f,-.31f};p.time=.71f;p.yaw=.73f;p.height=1.66f;
    const auto turn=glm::angleAxis(p.yaw,vec3(0,1,0));
    auto& controls=left?p.leftFingers:p.rightFingers;
    auto& thumb=left?p.leftThumb:p.rightThumb;
    auto& grip=left?p.leftGrip:p.rightGrip;
    grip=.035f;
    (left?p.leftTarget:p.rightTarget)=p.feet+turn*vec3(left?.24f:-.24f,1.14f,.31f);
    (left?p.leftWeight:p.rightWeight)=1;
    (left?p.leftRotation:p.rightRotation)=turn*glm::angleAxis(1.12f,vec3(1,0,0));
    (left?p.leftRotationWeight:p.rightRotationWeight)=1;
    (left?p.rightFingers:p.leftFingers)={.2f,.47f,.41f,.1f,.5f};
    (left?p.rightThumb:p.leftThumb)={turn,.42f,.51f};
    actor.update(p);
    const auto palm=left?actor.leftHand():actor.rightHand();
    const auto q=left?actor.leftPalmRotation():actor.rightPalmRotation();
    auto sphere=[&](vec3 rel,float radius){return ContactObject{palm+q*rel,{},q,radius};};
    auto ball=sphere({left?-.009f:.009f,.035f,.059f},.042f);
    ContactObject box{palm+q*vec3(0,.045f,.04f),{.08f,.09f,.015f},q};
    auto saved=actor.skinMatrices();
    auto initial=p;
    check(!fit.available()&&fit.storageBytes()==0&&!fit.apply(actor,plain,p,ball,1,false)&&both(p,initial),"unbound changed pose");
    fit.bind(asset,left);
    check(fit.available()&&fit.storageBytes()>0,"missing hand calibration");
    auto bytes=fit.storageBytes();
    auto shared=fit;
    shared.bind(actor,left);
    check(shared.storageBytes()==bytes&&saved==actor.skinMatrices(),"binding changed actor");
    auto quiet=[&](ContactObject body,float weight=1,bool authored=false){
        const auto before=p;
        check(!fit.apply(actor,plain,p,body,weight,authored)&&both(p,before),"guard did not preserve inputs");
    };
    quiet(ball,1,true);
    quiet(ball,0);
    quiet(box,.43f,true);
    quiet(sphere({.04f,0,-.052f},.036f));
    quiet(sphere({0,0,.62f},.04f));
    quiet(sphere({0,.035f,.038f},.003f));
    quiet(sphere({0,0,.14f},.11f));
    auto reversed=box;reversed.position=palm-q*vec3(0,0,.036f);quiet(reversed);
    p.bindPose=true;quiet(ball);p.bindPose=false;
    controls={0,.42f,0,.1f,.8f};quiet(ball);controls=left?initial.leftFingers:initial.rightFingers;
    const auto nan=std::numeric_limits<float>::quiet_NaN();
    for(float bad:{-.01f,1.01f,nan})invalid([&]{fit.apply(actor,plain,p,ball,bad,false);});
    for(float bad:{-.01f,nan,std::numeric_limits<float>::infinity()})
        invalid([&]{fit.apply(actor,plain,p,box,1,false,bad);});
    for(float bad:{-.01f,nan})invalid([&]{auto o=ball;o.radius=bad;fit.apply(actor,plain,p,o,1,false);});
    invalid([&]{auto o=box;o.half.z=0;fit.apply(actor,plain,p,o,1,false);});
    invalid([&]{auto o=box;o.rotation.w=nan;fit.apply(actor,plain,p,o,1,false);});
    invalid([&]{auto o=box;o.rotation=quat(0,0,0,0);fit.apply(actor,plain,p,o,1,false);});
    invalid([&]{auto o=box;o.position.z=nan;fit.apply(actor,plain,p,o,1,false);});
    invalid([&]{fit.apply(other,plain,p,ball,1,false);});
    check(both(initial,p)&&actor.skinMatrices()==saved,"failed guard mutated pose");

    // Only separation beyond the artist's own gap drives release. Test the
    // raw suggestion before IK to distinguish fade from pose resampling.
    for(auto body:{box,ball}){
        auto near=p,defaultGap=p;
        check(fit.apply(actor,plain,near,body,1,false,0),"missing fit at authored gap");
        check(fit.apply(actor,plain,defaultGap,body,1,false)&&both(near,defaultGap),"changed default gap");
        auto far=p;
        check(!fit.apply(actor,plain,far,body,1,false,.05f)&&both(far,p),"followed distant body");
        auto prior=left?near.leftFingers:near.rightFingers;
        float peak{};
        for(int j=1;j<=96;++j){
            auto moving=body;
            const float excess=.05f*j/96;
            moving.position+=q*vec3(0,0,excess);
            auto next=p;
            const bool active=fit.apply(actor,plain,next,moving,1,false,excess);
            if(j==96)check(!active&&both(next,p),"release did not finish");
            auto current=left?next.leftFingers:next.rightFingers;
            for(int d=1;d<5;++d){
                if(current[d]<0)current[d]=grip;
                peak=std::max(peak,std::abs(prior[d]-current[d]));
            }
            prior=current;
        }
        std::cout<<"release="<<(body.radius>0?"sphere":"box")<<" max_delta="<<peak<<'\n';
        check(peak<.035f,"release changed finger control abruptly");
    }

    // Partial blend should never clamp the artist's initial value at w=0.
    grip=1;
    check(fit.apply(actor,plain,p,box,.000001f,false),"unexpected unavailable calibration");
    for(int i=1;i<5;++i)check(std::abs(controls[i]-1.f)<.000002f,"curl jump near zero weight");
    p=initial;
    auto full=p;
    check(fit.apply(actor,plain,full,ball,1,false),"no response on sphere");
    otherPose(full,p,left);
    auto partial=p;
    check(fit.apply(actor,plain,partial,ball,.25f,false),"no partial response");
    for(int d=1;d<5;++d){
        const auto lo=(left?partial.leftFingers:partial.rightFingers)[d];
        const auto hi=(left?full.leftFingers:full.rightFingers)[d];
        check(lo>=0&&hi>=0&&std::abs(lo-std::lerp(grip,hi,.25f))<.000002f,"incorrect partial curl");
    }
    auto replay=p;
    check(shared.apply(actor,plain,replay,ball,1,false)&&both(replay,full),"non-deterministic proposal");
    check(actor.skinMatrices()==saved,"proposal modified actual skin");
    controls[1]=0;controls[3]=.43f;thumb={glm::angleAxis(.38f,vec3(1,0,0)),.8f,.53f};
    auto direct=p;
    check(fit.apply(actor,plain,p,ball,1,false)&&controls[1]==0&&controls[3]==.43f&&
          controls[2]>=0&&controls[4]>=0&&same(thumb,left?direct.leftThumb:direct.rightThumb),
          "explicit finger or thumb control overwritten");
    otherPose(p,direct,left);
    p=initial;
    check(fit.apply(actor,plain,p,box,1,false)&&thumb.weight==0&&controls[0]<0,"box changed thumb");
    const std::string side=left?"left.":"right.";
    const std::array<std::string,5> digits{"thumb","index","middle","ring","little"};
    for(int d=0;d<5;++d){
        p=initial;
        Json request={{"duration",2.0}};
        auto& tracks=request["skeleton"]["fingers"]=Json::array();
        tracks.push_back({{"target",side+digits[d]},{"keys",Json::array({{{"t",0},{"value",0}},
                                                                         {{"t",2},{"value",.56}}})}});
        Animation authored;
        studio::score_test::compileScore(authored,request,actor);
        authored.update(actor,p);
        auto before=actor.skinMatrices();
        auto old=p;
        check(authored.hasFingerTrack(left,d),"test omitted author track");
        check(fit.apply(actor,authored,p,ball,1,false)&&controls[d]<0,"overwrote animated bend");
        check(d!=0||thumb.weight==0,"overwrote animated thumb");
        for(int i=1;i<5;++i)if(i!=d)check(controls[i]>=0,"suppressed unrelated fingers");
        otherPose(p,old,left);
        check(before==actor.skinMatrices(),"proposal modified animated palette");
        authored.update(actor,p);
        auto repeated=actor.skinMatrices();
        authored.update(actor,old);
        check(fit.apply(actor,authored,old,ball,1,false)&&both(p,old),"changed suggestion after resampling");
        authored.update(actor,old);
        check(actor.skinMatrices()==repeated,"pose replay differed");
    }
    shared.bind(other,!left);
    p=initial;plain.update(actor,p);
    check(fit.apply(actor,plain,p,ball,1,false)&&both(p,full),"rebind of copy changed shared calibration");
    std::cout<<"left="<<left<<" bytes="<<bytes<<" authored_tracks=5 guards=pass\n";
}

// A digit includes only triangles whose three vertices agree. Excluding the
// web avoids counting ordinary shared boundaries as self-intersections.
struct Stats {
    int before{},after{},opposed{},count{};
    double minGap=1,maxGap=-1;
    float jump{};
};
struct Measure {
    SurfaceAudit all;
    SurfaceAudit finger[5];
    std::vector<vec3> points;
    std::vector<uint32_t> ids;
    Measure(const Character& actor,bool left){
        auto triangles=actor.handTriangles(left);
        all.bind(actor,LimbSection::Hand,left);
        std::vector<glm::uvec3> inside[5];
        std::vector<uint8_t> marked(actor.vertices().size());
        points.resize(marked.size());
        for(auto t:triangles){
            const int d=actor.handDigit(t.x,left);
            if(d<0||actor.handDigit(t.y,left)!=d||actor.handDigit(t.z,left)!=d)continue;
            inside[d].push_back(t);
            for(auto i:{t.x,t.y,t.z})if(!marked[i]){
                marked[i]=1;ids.push_back(i);
            }
        }
        for(int d=0;d<5;++d)finger[d].bind(inside[d],points.size());
    }
    int inspect(const Character& actor,const ContactObject& obj,Stats* stats){
        auto shape=[&](SurfaceAudit& s){
            return obj.radius>0?s.sphere(obj.position,obj.radius):s.box(obj.position,obj.half,obj.rotation);
        };
        if(stats){
            all.refit(actor);
            auto gap=shape(all).gap;
            stats->minGap=std::min(stats->minGap,gap);
            stats->maxGap=std::max(stats->maxGap,gap);
            check(gap>=0&&gap<=.0008,"contact clearance outside tolerance");
        }
        for(auto i:ids)points[i]=actor.surfacePoint(i);
        int touching=0;
        bool thumb=false,opposing=false;
        for(int d=0;d<5;++d){
            finger[d].refit(points);
            if(shape(finger[d]).gap<=.001){
                ++touching;
                thumb|=d==0;
                opposing|=d==1||d==2;
            }
            if(stats)for(int j=0;j<d;++j)
                check(!finger[d].query(finger[j]).crossings,"digits crossed during fit");
        }
        if(stats){
            stats->opposed+=thumb&&opposing;
            ++stats->count;
        }
        return touching;
    }
};

struct Trial {
    float x,y,radius;
    bool ramp;
};
constexpr Trial trials[]={
    {0,.055f,0,false},{0,.051f,0,false},{0,.031f,.022f,false},
    {.017f,.041f,.022f,false},{0,.027f,.054f,false},
    {.015f,.050f,.022f,true},{.028f,.046f,.022f,true},{.036f,.035f,.044f,true},
    {0,.033f,0,false}
};
using Results=std::array<Stats,std::size(trials)>;
void sequence(Character& actor,bool left,int count,Results& results){
    FingerFit fit;fit.bind(actor,left);
    HandProbe probe;probe.bind(actor,left);
    actor.cacheArms(true);
    Measure geometry(actor,left);
    Animation clips;
    const auto sign=left?-1.f:1.f;
    auto control=actor.instance();
    for(size_t j=0;j<results.size();++j){
        const auto item=trials[j];
        auto& stats=results[j];
        FingerControls prior{};
        for(int i=0;i<count;++i){
            const float u=6.2831853f*i/count;
            CharacterPose p{};
            p.height=1.72f+.071f*std::sin(1.3f*u);
            p.time=u;p.yaw=std::sin(u);
            p.feet={.21f*std::sin(2*u),0,.13f*std::cos(u)};
            p.leftGrip=.03f;p.rightGrip=.06f;
            const auto facing=glm::angleAxis(p.yaw,vec3(0,1,0));
            auto& target=left?p.leftTarget:p.rightTarget;
            target=p.feet+facing*vec3(-sign*(.26f+.021f*std::sin(2*u)),1.16f+.057f*std::cos(u),
                                       .304f+.026f*std::sin(1.5f*u));
            (left?p.leftWeight:p.rightWeight)=1;
            (left?p.leftRotation:p.rightRotation)=facing*glm::angleAxis(1.11f+.12f*std::sin(u),vec3(1,0,0));
            (left?p.leftRotationWeight:p.rightRotationWeight)=1;
            actor.update(p);
            const auto palm=left?actor.leftHand():actor.rightHand();
            const auto hand=left?actor.leftPalmRotation():actor.rightPalmRotation();
            // Moving rim under the intermediate phalanges, fingertips overhanging.
            const bool rim=j==8;
            const auto rotation=hand*glm::angleAxis(j==1?.18f*std::cos(2*u):rim?.22f*std::sin(u):0.f,
                                                     glm::normalize(rim?vec3(.12f,0,1):vec3(.7f,1,0)));
            const vec3 size=rim?vec3(.18f,.050f,.018f):vec3(.072f,.079f,.018f);
            const float z=item.radius>0?.017f+item.radius:(j==0?.029f:.028f)+size.z;
            const vec3 center{sign*(item.x+.003f*std::sin(2*u)),item.y+.004f*std::cos(u),z+.003f*std::sin(u)};
            ContactObject obj{palm+rotation*center,size,rotation,item.radius};
            auto sample=[&]{
                return item.radius>0?probe.sphere(actor,obj.position,item.radius):probe.box(actor,obj.position,size,rotation);
            };
            SurfaceFit surface;
            const float desired=rim?.00068f:.00035f;
            surface.begin(obj,palm,hand,target,sample().gap,desired,.035f,1);
            auto settle=[&]{
                for(int n=0;n<SurfaceFit::maxSteps&&surface.update(sample(),n);++n){
                    target=surface.target();
                    if(!actor.redirectArm(left,p))actor.update(p);
                }
            };
            settle();
            stats.before+=geometry.inspect(actor,obj,nullptr);
            const float weight=item.ramp?.5f*(1-std::cos(u)):1;
            if(fit.apply(actor,clips,p,obj,weight,false,std::max(0.f,surface.desired-desired))){
                clips.update(actor,p);
                surface.retighten();
                settle();
            }
            control.update(p);
            check(control.skinMatrices()==actor.skinMatrices(),"arm redirect lost a proposed finger control");
            stats.after+=geometry.inspect(actor,obj,&stats);
            auto bends=left?p.leftFingers:p.rightFingers;
            for(auto& digit:bends)if(digit<0)digit=left?p.leftGrip:p.rightGrip;
            const auto& thumb=left?p.leftThumb:p.rightThumb;
            bends[0]=thumb.rotation.z*thumb.weight;
            if(i)for(int k=0;k<5;++k)stats.jump=std::max(stats.jump,std::abs(bends[k]-prior[k]));
            prior=bends;
        }
    }
}
}
int main(int argc,char** argv)try{
    check(argc>=2,"missing character asset root");
    Character first,second,disabled;
    auto root=std::filesystem::path(argv[1]);
    first.load(root/"studio.glb");second.load(root/"companion.glb");
    CharacterImportOptions opts{};
    opts.refineUnarticulatedHands=false;
    disabled.load(root/"studio.glb",opts);
    for(bool left:{false,true}){
        FingerFit fit;fit.bind(disabled,left);
        Animation clips;CharacterPose p{};
        check(!fit.available()&&!fit.apply(disabled,clips,p,{},1,false),"unsupported rig changed");
    }
    for(bool left:{false,true}){
        protect(first,second,left);
        protect(second,first,left);
    }
    const int count=argc>2?std::stoi(argv[2]):24;
    check(count>=24&&count<=960,"expected 24 to 960 samples");
    Results results{};
    for(auto* item:{&first,&second})for(bool left:{false,true})
        sequence(*item,left,count,results);
    for(size_t j=0;j<results.size();++j){
        auto& r=results[j];
        std::cout<<"trial="<<j<<" frames="<<r.count<<" gap_mm="<<r.minGap*1000<<","<<r.maxGap*1000
                 <<" contacts="<<double(r.before)/r.count<<"->"<<double(r.after)/r.count
                 <<" opposing="<<r.opposed<<" max_delta="<<r.jump<<'\n';
        check(r.count==count*4&&r.jump<.32f,"abrupt finger control switch");
        if(!trials[j].ramp)check(r.after>r.before+r.count/2,"no contact coverage improvement");
        if(j<2||j==4)check(r.after>=3*r.count,"missing fingers on the broad support");
        if(j==1)check(r.jump<.20f,"abrupt change of support on a tilted plate");
        if(j==8)check(r.after>=2*r.count&&r.jump<.10f&&r.minGap>=.00066&&r.maxGap<=.0007,
                      "lost the intermediate pads on a moving rim");
        if(j==3)check(r.opposed>=r.count/3,"lost the thumb and index/middle pinch");
        if(j==4)check(r.opposed>=r.count*2/3,"lost the large sphere wrap");
    }
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
