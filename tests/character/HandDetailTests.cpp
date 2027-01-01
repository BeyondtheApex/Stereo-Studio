#include "character/Character.hpp"
#include "character/HandProbe.hpp"
#include "character/PressureProbe.hpp"
#include "character/SurfaceAudit.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace studio;
namespace {
using glm::uvec3;
using glm::vec3;
using glm::vec2;
void check(bool condition,const char* message){
    if(!condition)throw std::runtime_error(message);
}
float det(vec2 a,vec2 b){return a.x*b.y-a.y*b.x;}
bool isNail(const Character& actor,const CharacterPrimitive& part){
    return actor.materials().at(part.material).kind==CharacterMaterial::Kind::Nail;
}
std::vector<uint8_t> nailVertices(const Character& actor){
    std::vector<uint8_t> mask(actor.vertices().size());
    for(const auto& part:actor.primitives())if(isNail(actor,part)){
        const auto& m=actor.materials().at(part.material);
        check(m.roughness>0&&m.roughness<1&&m.alphaMode==CharacterMaterial::AlphaMode::Opaque,
              "invalid nail material");
        for(uint32_t i=0;i<part.indexCount;++i)mask.at(actor.indices().at(part.firstIndex+i))=1;
    }
    return mask;
}
struct NailAudit {
    SurfaceAudit bed,top,rim;
    std::vector<vec3> positions;
    std::vector<uint32_t> ids,center,tops,sides;
    std::vector<uvec3> upper;
    std::array<std::vector<uvec3>,5> byDigit;
    std::vector<glm::uvec2> skirt;
    HandProbe probe,original;
    PressureProbe pressure;
    int intersections{},rimHits{},weak{},count{},active{},flips{};
    double nearest=1,farthest=0,drift=0,pressureGap=1;
    float longest{};
    size_t open{},rays{};
    bool left;
    uint32_t tipCount{};
    static constexpr float radius=.042f;
    NailAudit(Character& actor,Character& raw,bool side,const std::vector<uint8_t>& nails):left(side){
        probe.bind(actor,left);
        original.bind(raw,left);
        pressure.bind(actor,left,radius);
        pressure.seal();
        check(pressure.ready(),"missing pressure topology");
        std::vector<uvec3> base,edge;
        const auto size=actor.vertices().size();
        positions.resize(size);
        std::array<unsigned,5> area{};
        std::vector<uint8_t> visited(size);
        for(auto t:actor.handTriangles(left)){
            for(int j=0;j<3;++j)if(!visited[t[j]]){
                visited[t[j]]=1;ids.push_back(t[j]);
            }
            check(nails[t.x]==nails[t.y]&&nails[t.x]==nails[t.z],"mixed material triangle");
            if(!nails[t.x]){
                base.push_back(t);
                const int d=actor.handDigit(t.x,left);
                if(d>=0&&actor.handDigit(t.y,left)==d&&actor.handDigit(t.z,left)==d)byDigit[d].push_back(t);
                continue;
            }
            const auto a=vec2(actor.vertices()[t.x].uv);
            const auto b=vec2(actor.vertices()[t.y].uv);
            const auto c=vec2(actor.vertices()[t.z].uv);
            auto winding=det(b-a,c-a);
            check(winding>=0,"reversed UV triangle");
            if(winding>0){
                upper.push_back(t);
                const int d=actor.handDigit(t.x,left);
                check(d>=0&&d<5&&actor.handDigit(t.y,left)==d&&actor.handDigit(t.z,left)==d,
                      "nail spans multiple fingers");
                ++area[d];
            }else edge.push_back(t);
        }
        check(!base.empty()&&!edge.empty()&&!upper.empty(),"missing hand or nail section");
        for(auto n:area)check(n>=40,"missing dorsal nail");
        std::fill(visited.begin(),visited.end(),0);
        for(auto i:pressure.vertices())visited[i]=1;
        for(auto i:ids)if(nails[i]){
            ++tipCount;
            check(visited[i],"pressure topology excludes part of a nail");
            const auto& v=actor.vertices()[i];
            check(glm::all(glm::greaterThanEqual(vec2(v.uv),vec2(0)))&&
                  glm::all(glm::lessThanEqual(vec2(v.uv),vec2(1)))&&v.uv.z==0&&v.uv.w==0,"invalid nail UV");
            check(std::abs(glm::length(vec3(v.normal))-1)<.0001f&&
                  std::abs(glm::length(vec3(v.tangent))-1)<.0001f&&
                  std::abs(glm::dot(vec3(v.normal),vec3(v.tangent)))<.0001f,"invalid nail tangent frame");
            check(std::abs(glm::dot(v.weights,glm::vec4(1))-1)<.00001f,"invalid skin weights");
            for(int k=0;k<4;++k)check(v.weights[k]>=0&&v.joints[k]<actor.skinMatrices().size(),"invalid skin slot");
            check(actor.morphRanges().empty()||actor.morphRanges()[i].y==0,"nail references a face delta");
            if(glm::distance(vec2(v.uv),vec2(.5f))<.012f)center.push_back(i);
            if(glm::distance(vec2(v.uv),vec2(.5f))<=.435f)tops.push_back(i);
        }
        check(center.size()==5,"missing or duplicate nail center");
        std::fill(visited.begin(),visited.end(),0);
        for(auto t:upper)for(int k=0;k<3;++k)visited[t[k]]=1;
        for(auto i:ids)if(nails[i]&&!visited[i])sides.push_back(i);
        check(!sides.empty(),"missing inset rim");
        for(auto t:edge)for(int k=0;k<3;++k){
            auto a=t[k],b=t[(k+1)%3];
            if(visited[a]==visited[b]||actor.vertices()[a].uv!=actor.vertices()[b].uv)continue;
            if(!visited[a])std::swap(a,b);
            if(std::ranges::find(skirt,glm::uvec2(a,b))==skirt.end())skirt.push_back({a,b});
        }
        check(skirt.size()==sides.size(),"missing or duplicate rim mates");
        bed.bind(base,size);
        top.bind(upper,size);
        rim.bind(edge,size);
    }

    // Follow the actual material edge through the finger. The nearest
    // triangle at an inset endpoint can be an adjacent crease or fingertip.
    bool anchored(int digit,vec3 from,vec3 to)const{
        const auto ray=to-from;
        for(auto t:byDigit.at(digit)){
            vec3 a=positions[t.x],e=positions[t.y]-a,f=positions[t.z]-a;
            const auto h=glm::cross(ray,f);
            const float det=glm::dot(e,h);
            if(std::abs(det)<1.e-16f)continue;
            const auto s=from-a;
            const float u=glm::dot(s,h)/det;
            if(u<-.0001f||u>1.0001f)continue;
            const auto q=glm::cross(s,e);
            const float v=glm::dot(ray,q)/det;
            if(v<-.0001f||u+v>1.0001f)continue;
            const float distance=glm::dot(f,q)/det;
            if(distance>=0&&distance<=1)return true;
        }
        return false;
    }

    void inspect(Character& actor,Character& raw,float grip){
        auto palm=left?actor.leftHand():actor.rightHand();
        auto q=left?actor.leftPalmRotation():actor.rightPalmRotation();
        for(auto i:ids)positions[i]=actor.surfacePoint(i);
        top.refit(positions);
        bed.refit(positions);
        rim.refit(positions);
        const auto contact=top.query(bed);
        intersections+=int(contact.crossings);
        rimHits+=rim.query(bed).crossings>0;
        ++count;
        for(auto i:center){
            auto gap=bed.sphere(positions[i],.000001).gap+.000001;
            nearest=std::min(nearest,gap);
            farthest=std::max(farthest,gap);
        }
        for(auto i:tops){
            const auto hit=bed.sphere(positions[i],.000001);
            const auto normal=glm::normalize(glm::mat3(actor.skinMatrix(i))*vec3(actor.vertices()[i].normal));
            auto offset=glm::dot(positions[i]-vec3(hit.a),normal);
            if(offset<-.00015f)++weak;
        }
        for(auto pair:skirt){
            const int d=actor.handDigit(pair.x,left);
            ++rays;
            if(!anchored(d,positions[pair.x],positions[pair.y])){
                if(open<6)std::cout<<"rim_open="<<left<<","<<count<<","<<d<<" uv="<<actor.vertices()[pair.x].uv.x<<","<<actor.vertices()[pair.x].uv.y<<'\n';
                ++open;
            }
        }
        for(auto t:upper){
            const auto a=positions[t.x],b=positions[t.y],c=positions[t.z];
            longest=std::max({longest,glm::distance(a,b),glm::distance(b,c),glm::distance(c,a)});
            const auto n=glm::cross(b-a,c-a);
            const auto originalNormal=glm::mat3(actor.skinMatrix(t.x))*vec3(actor.vertices()[t.x].normal);
            if(glm::dot(n,originalNormal)<=0)++flips;
        }
        // Unilateral contact probes must see the fingertip profile on the
        // palm side even with a separate curved surface on the reverse.
        const vec3 half(.17f,.16f,.016f);
        auto support=palm+q*vec3(0,.043f,.15f);
        drift=std::max(drift,double(std::abs(original.box(raw,support,half,q).gap-probe.box(actor,support,half,q).gap)));
        auto ball=support;
        for(int i=0;i<8;++i){
            auto hit=probe.sphere(actor,ball,radius);
            if(std::abs(hit.gap-.0001f)<.00001f)break;
            ball+=hit.normal*(hit.gap-.0001f);
        }
        auto distance=probe.sphere(actor,ball,radius).gap;
        if(grip<.51f)drift=std::max(drift,double(std::abs(original.sphere(raw,ball,radius).gap-distance)));
        PressureInput input{ball,radius,1};input.exact=true;
        auto squeeze=pressure.sample(actor,input);
        if(squeeze.packet.active()){
            ++active;
            SurfaceAudit all;
            all.bind(actor,LimbSection::Hand,left);
            all.refit(actor,pressure,squeeze.packet);
            pressureGap=std::min(pressureGap,all.sphere(ball,radius).gap);
        }
    }
    void report()const{
        std::cout<<"left="<<left<<" vertices="<<tipCount<<" poses="<<count
                 <<" lift_mm="<<nearest*1000<<","<<farthest*1000
                 <<" top_crossings="<<intersections<<" rim_contacts="<<rimHits
                 <<" flips="<<flips<<" max_edge="<<1000*longest<<" recessed="<<weak
                 <<" open_edges="<<open<<"/"<<rays<<" drift_mm="<<1000*drift<<" pressure_active="<<active<<" pressure_gap_mm="<<pressureGap*1000<<'\n';
        check(nearest>.00022&&farthest<.00125,"nail bed detached or recessed");
        check(count==17&&rimHits==count&&open==0,"exposed side of nail rim");
        check(!intersections&&!weak&&!flips&&longest<.0035f,"exposed nail penetrated or distorted");
        check(drift<.00005,"nail altered the finger pad support");
        check(pressureGap>=0&&active==count,"pressure probe failed with detailed geometry");
    }
};

void verify(const std::filesystem::path& file){
    std::cout<<file.filename().string()<<'\n';
    Character raw,actor,off;
    raw.load(file);
    CharacterImportOptions options;
    options.refineHandDetail=true;
    actor.load(file,options);
    check(std::ranges::none_of(raw.primitives(),[&](auto p){return isNail(raw,p);}),"detail enabled unexpectedly");
    check(actor.materials().size()==raw.materials().size()+1&&
          actor.primitives().size()==raw.primitives().size()+1,"unexpected number of extra batches");
    check(actor.vertices().size()>raw.vertices().size()&&actor.indices().size()>raw.indices().size(),
          "no detail mesh");
    check(actor.morphRanges().empty()||actor.morphRanges().size()==actor.vertices().size(),"invalid morph range size");
    check(actor.skinMatrices().size()==raw.skinMatrices().size()&&actor.morphNames()==raw.morphNames(),
          "detail changed the animation interface");
    const auto mask=nailVertices(actor);
    options.refineUnarticulatedHands=false;
    off.load(file,options);
    check(std::ranges::none_of(off.primitives(),[&](auto p){return isNail(off,p);}),
          "generated nails without a calibrated hand");
    options.refineUnarticulatedHands=true;
    options.loadExpressionProfile=false;
    off.load(file,options);
    check(off.morphRanges().empty()&&off.vertices().size()==actor.vertices().size(),
          "unexpected dependence on facial morphs");
    auto instance=actor.instance();
    check(actor.sharesAsset(instance)&&actor.vertices().data()==instance.vertices().data(),
          "detail was rebuilt on instancing");
    NailAudit right(actor,raw,false,mask),left(actor,raw,true,mask);
    for(int k=0;k<=16;++k){
        CharacterPose p;
        const float grip=float(k%9)/8;
        p.time=.2f*k;
        p.yaw=.20f*k;
        p.height=1.72f+.07f*std::sin(.25f*k);
        p.leftGrip=p.rightGrip=grip;
        if(k>=9){
            for(int side:{-1,1}){
                auto& thumb=side<0?p.leftThumb:p.rightThumb;
                vec3 v(1.49f-.46f*grip,side*(.29f-.29f*grip),side*(-.90f+1.98f*grip));
                thumb.rotation=glm::angleAxis(glm::length(v),glm::normalize(v));
                thumb.flexion=.70f;
                thumb.weight=1;
            }
        }
        raw.update(p);
        actor.update(p);
        check(raw.skinMatrices()==actor.skinMatrices(),"detail changed skeletal animation");
        right.inspect(actor,raw,grip);
        left.inspect(actor,raw,grip);
    }
    right.report();
    left.report();
    check(right.tipCount+left.tipCount==std::ranges::count(mask,uint8_t(1)),"nail outside hand topology");
}
}
int main(int argc,char** argv)try{
    check(argc==2,"missing assets directory");
    const std::filesystem::path root(argv[1]);
    for(auto model:{"studio.glb","companion.glb"})verify(root/model);
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
