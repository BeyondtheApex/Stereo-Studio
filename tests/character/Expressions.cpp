#include "Score.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace studio;
using glm::vec3;
using glm::vec4;
using Json=nlohmann::json;
using Path=std::filesystem::path;
void require(bool ok,const char* message) { if(!ok)throw std::runtime_error(message); }
template<class Op>void reject(Op f) {
    try{f();}catch(const std::exception&){return;}
    throw std::runtime_error("expected rejection");
}
size_t channel(const Character& c,const std::string& name) {
    auto& names=c.morphNames();
    auto it=std::find(names.begin(),names.end(),name);
    require(it!=names.end(),"missing morph channel");
    return size_t(it-names.begin());
}
vec3 skin(const Character& c,size_t i,float* occlusion=nullptr) {
    const auto& v=c.vertices()[i];
    vec4 p=v.position;
    if(!c.morphRanges().empty()) {
        auto region=c.morphRanges()[i];
        for(uint32_t j=0;j<region.y;++j) {
            auto& delta=c.morphDeltas()[region.x+j];
            auto value=c.morphWeights()[size_t(delta.position.w)];
            p+=vec4(vec3(delta.position),0)*value;
            if(occlusion)*occlusion+=delta.normal.w*value;
        }
    }
    vec3 value{};
    for(int j=0;j<4;++j)if(v.weights[j]>0)value+=vec3(c.skinMatrices()[v.joints[j]]*p)*v.weights[j];
    return value;
}
// Drop the first actual glTF target. "Tuck" moves from index one to zero.
// Reuse the same authored score against both imports, including reverse seeks.
void missing(const Path& original) {
    struct Scratch {
        Path path;
        ~Scratch(){std::error_code ec;std::filesystem::remove(path,ec);}
    };
    auto gltf=Json::parse(std::ifstream(original));
    gltf.erase("animations");
    auto& mesh=gltf.at("meshes").at(0);
    for(auto row:{&gltf.at("nodes").at(1).at("weights"),&mesh.at("weights"),&mesh.at("extras").at("targetNames"),
                  &mesh.at("primitives").at(0).at("targets")})row->erase(row->begin());
    const auto stamp=std::chrono::steady_clock::now().time_since_epoch().count();
    auto file=std::filesystem::temp_directory_path()/("studio-morph-"+std::to_string(stamp)+".gltf");
    std::ofstream out(file,std::ios::out|std::ios::noreplace);
    require(bool(out),"cannot create replacement morph asset");
    Scratch generated{file};
    out<<gltf;out.close();
    Character before,after;
    before.load(original);after.load(file);
    auto scene=Json::parse(R"({"duration":2,"skeleton":{
        "bones":[{"joint":"Joint","mode":"additive","keys":[{"t":0,"value":[0,0,0,1]},{"t":2,"value":[0,1,0,3]}]}],
        "expressions":[{"target":"Raise","optional":true,"keys":[{"t":0,"value":0},{"t":2,"value":1}]},
                       {"target":"Tuck","mode":"additive","keys":[{"t":0,"value":0.15},{"t":2,"value":0.4}]}]}})");
    Animation full,shortened;
    score_test::compileScore(full,scene,before);
    score_test::compileScore(shortened,scene,after);
    auto first=full.motionReport(),second=shortened.motionReport();
    require(first["expressions"]==Json{{"Raise",0},{"Tuck",1}}&&first["missingExpressions"].empty()&&
            second["expressions"]==Json{{"Tuck",0}}&&second["missingExpressions"]==Json::array({"Raise"}),
            "missing or shifted morph was not diagnosed");
    auto broken=[&](const Json& ir){
        reject([&]{score_test::compileScore(shortened,ir,after);});
        require(shortened.motionReport()==second,"failed reload changed shape binding");
    };
    for(int i=0;i<5;++i){
        auto copy=scene;
        auto& channels=copy["skeleton"]["expressions"];
        if(i==0)channels[0].erase("optional");
        if(i==1)channels[0]["keys"][1]["t"]=0;
        if(i==2)channels.push_back(Json(channels.at(0)));
        if(i==3)channels[1]["target"]="Tukc";
        if(i==4)copy["skeleton"]["fingers"]=channels;
        broken(copy);
    }
    CharacterPose p;
    for(int step=0;step<=480;++step){
        p.time=(step<=240?step:480-step)/120.f;
        full.update(before,p);shortened.update(after,p);
        require(before.morphWeights()[1]==after.morphWeights()[0]&&before.skinMatrices()==after.skinMatrices(),
                "removing a morph changed another channel or the body pose");
    }
    require(before.morphWeights()[0]==0&&after.morphWeights()[0]>.54f,"expected independent expression motion");
    std::cout<<"morph_swap frames=481 before="<<first.dump()<<" after="<<second.dump()<<'\n';
    scene["skeleton"].erase("bones");
    scene["skeleton"]["expressions"].erase(1);
    score_test::compileScore(shortened,scene,after);
    require(!shortened.active()&&shortened.motionReport()["missingExpressions"]==Json::array({"Raise"}),
            "empty fallback lost its diagnostic or kept evaluating");
    score_test::compileScore(shortened,scene,before);
    require(shortened.active()&&shortened.motionReport()["missingExpressions"].empty(),"restored channel missing");
}
void fixture(const Path& file) {
    Character c;c.load(file);
    require(c.morphRanges().size()==3&&c.morphDeltas().size()==3,"wrong sparse rows");
    require(c.morphRanges()[0].y==0&&c.morphRanges()[1].y==1&&c.morphRanges()[2].y==2,
            "dense and sparse rows did not merge");
    require(c.morphNames()==std::vector<std::string>{"Raise","Tuck"},"glTF extras.targetNames missing");
    auto expect=[&](float a,float b) {
        const auto& w=c.morphWeights();
        require(w.size()==2&&std::abs(w[0]-a)<.000001f&&std::abs(w[1]-b)<.000001f,
                "morph interpolation, default or override mismatch");
    };
    expect(.3f,.4f);
    CharacterPose p;
    p.clip=0;p.time=.5f;
    c.update(p);
    expect(.25f,.75f);
    // Independently apply a known 10 cm Y and 8 cm Z displacement.
    auto raised=skin(c,2);
    require(glm::distance(c.surfacePoint(2),raised)<.000001f,"surface point ignored a sparse morph");
    require(std::abs(raised.y-(1+.1f*.25f)*1.72f)<.000002f&&std::abs(raised.z-.08f*.75f*1.72f)<.000002f,
            "morph not applied in bind space");
    const auto& n=c.morphDeltas()[2].normal;
    require(n.w==0&&std::abs(n.y-.02f)<1.e-7f,"normal delta or material weight changed");
    p.clip=1;c.update(p);expect(.1f,.2f);
    p.clip=2;p.time=1;c.update(p);expect(.625f,.45f);
    p.blendClip=0;p.clipBlend=.5f;c.update(p);expect(.5625f,.475f);
    p={};p.time=1;
    Animation motion;
    auto json=Json::parse(R"({"duration":2,"skeleton":{"clips":[{"clip":"ease","start":0,"end":2}],
        "expressions":[{"target":"Raise","weight":0.4,"keys":[{"t":0,"value":0.1}]},
                       {"target":"Tuck","mode":"additive","keys":[{"t":0,"value":0.2}]}]}})");
    studio::score_test::compileScore(motion,json,c);motion.update(c,p);
    expect(.415f,.65f);
    std::array<float,2> overrideValues{.9f,.6f};
    p.morphValues=overrideValues;
    motion.update(c,p);
    expect(.9f,.6f);
    overrideValues[0]=std::numeric_limits<float>::quiet_NaN();
    reject([&]{motion.update(c,p);});
    expect(.9f,.6f);
    json["skeleton"]["expressions"][0]["target"]="missing";
    reject([&]{studio::score_test::compileScore(motion,json,c);});
    p.morphValues={};
    motion.update(c,p);expect(.415f,.65f);
    std::cout<<"glTF 2 morph targets, sparse/dense, normal, defaults, cubic/linear/step, layer, overrides and rollback verified\n";
}
struct Extent {
    float low{100},high{-100};
    void add(float x) {low=std::min(low,x);high=std::max(high,x);}
    float height()const{return high-low;}
};
void actor(const Path& engine,const char* script) {
    auto json=Json::parse(std::ifstream(engine/"authoring"/"examples"/script));
    auto file=engine/studio::score_test::scoreAsset(json).value();
    auto profile=file;profile.replace_extension(".face.json");
    auto landmarks=Json::parse(std::ifstream(profile));
    Character c;
    c.load(file);
    const auto levels=c.morphNames().size();
    require(levels==16&&c.morphRanges().size()==c.vertices().size(),"face profile missing");
    size_t cursor=0,activeVertices=0;
    for(auto row:c.morphRanges()) {
        require(row.x==cursor,"non-contiguous morph storage");
        activeVertices+=row.y>0;
        cursor+=row.y;
    }
    require(cursor==c.morphDeltas().size()&&activeVertices<c.vertices().size()/3,
            "morph storage not localized");
    for(auto d:c.morphDeltas()) {
        auto index=d.position.w;
        require(index>=0&&index<float(levels)&&index==std::floor(index),"bad morph index");
        require(glm::length(vec3(d.position))<.03f&&glm::length(vec3(d.normal))<2.001f,"bad morph delta");
    }
    CharacterPose p;
    p.bindPose=true;
    c.update(p);
    std::array<std::vector<size_t>,2> eyes;
    std::vector<size_t> mouth;
    std::vector<size_t> hands[2];
    float width=landmarks.at("eyeHalfWidth"),h=landmarks.at("lidHeight");
    auto eyeR=landmarks.at("rightEye").get<std::array<float,3>>();
    auto eyeL=landmarks.at("leftEye").get<std::array<float,3>>();
    auto lips=landmarks.at("mouth").get<std::array<float,3>>();
    for(size_t i=0;i<c.vertices().size();++i) {
        auto v=skin(c,i);
        if(v.y<1.1f&&std::abs(v.x)>.25f)hands[v.x>0].push_back(i);
        for(int s=0;s<2;++s) {
            const auto& eye=s?eyeL:eyeR;
            if(std::abs(v.x-eye[0])<width*.66f&&std::abs(v.y-eye[1])<h&&std::abs(v.z-eye[2])<.015f)eyes[s].push_back(i);
        }
        if(std::abs(v.x-lips[0])<.016f&&std::abs(v.y-lips[1])<.0065f&&std::abs(v.z-lips[2])<.013f)mouth.push_back(i);
    }
    std::vector<float> weights(levels);
    p.bindPose=false;
    p.morphValues=weights;
    c.update(p);
    auto measure=[&](const std::vector<size_t>& group){
        Extent y;
        for(auto i:group)y.add(skin(c,i).y);
        require(group.size()>8,"not enough facial vertices");
        return y.height();
    };
    float open=measure(eyes[0])+measure(eyes[1]),closedLips=measure(mouth);
    weights[channel(c,"eyeBlinkRight")]=weights[channel(c,"eyeBlinkLeft")]=1;
    weights[channel(c,"jawOpen")]=1;
    c.update(p);
    float closed=measure(eyes[0])+measure(eyes[1]),jawMotion=measure(mouth)-closedLips;
    float shadow=0;
    for(auto i:mouth){float value=0;skin(c,i,&value);shadow=std::max(shadow,value);}
    require(closed<.25f*open,"eyes failed to close");
    require(jawMotion>.008f&&shadow>.95f,"lip opening or shading ineffective");
    p={};c.update(p);
    const auto original=c.skinMatrices();
    float minBend=1,maxLeak=0;
    for(int side=0;side<2;++side) {
        for(int digit=0;digit<5;++digit) {
            auto q=p;(side?q.leftFingers:q.rightFingers)[digit]=1;c.update(q);
            float bend=0;
            for(int group=0;group<2;++group) {
                for(auto index:hands[group]) {
                    auto& v=c.vertices()[index];vec3 base{};
                    for(int k=0;k<4;++k)base+=vec3(original[v.joints[k]]*v.position)*v.weights[k];
                    auto d=glm::distance(skin(c,index),base);
                    if(group==side)bend=std::max(bend,d);
                    else maxLeak=std::max(maxLeak,d);
                }
            }
            minBend=std::min(minBend,bend);
        }
    }
    std::cout<<file.filename()<<" morph vertices="<<activeVertices<<" deltas="<<cursor<<" closed/open="<<closed/open
             <<" jaw excursion_m="<<jawMotion<<" least digit bend_m="<<minBend<<" opposite hand leak_m="<<maxLeak<<'\n';
    require(minBend>.012f&&maxLeak<.00001f,"isolated digit failed or leaked to other hand");
    Animation actorMotion;
    studio::score_test::compileScore(actorMotion,json,c);
    auto body=json,face=json;
    body["skeleton"].erase("expressions");
    face["skeleton"].erase("bones");face["skeleton"].erase("fingers");
    Animation bodyOnly,faceOnly;
    score_test::compileScore(bodyOnly,body,c);
    score_test::compileScore(faceOnly,face,c);
    auto samples=std::vector<std::vector<float>>{};
    const auto blink=channel(c,"eyeBlinkRight"),jaw=channel(c,"jawOpen"),smile=channel(c,"mouthSmileLeft");
    for(int i=0;i<=816;++i) {
        p.time=i/120.f;
        actorMotion.update(c,p);
        samples.push_back(c.morphWeights());
        const auto palette=c.skinMatrices();
        bodyOnly.update(c,p);
        require(c.skinMatrices()==palette,"face touched the body palette");
        faceOnly.update(c,p);
        require(c.morphWeights()==samples.back(),"bone or finger edit touched facial animation");
    }
    require(samples[107][blink]>.98f&&samples[210][smile]>.4f&&samples[312][jaw]>.5f,"script misalignment");
    for(int i=0;i<=816;++i) {
        int index=(107*i)%817;
        p.time=index/120.f;
        actorMotion.update(c,p);
        require(c.morphWeights()==samples[index],"facial seek changed weights");
    }
    auto invalid=json;
    invalid["skeleton"]["fingers"][0]["target"]="left.ear";
    reject([&]{studio::score_test::compileScore(actorMotion,invalid,c);});
    invalid=json;
    invalid["skeleton"]["fingers"][0]["keys"][0]["value"]=1.5;
    reject([&]{studio::score_test::compileScore(actorMotion,invalid,c);});
    invalid=json;
    invalid["skeleton"]["expressions"][0]["keys"][1]["t"]=0;
    reject([&]{studio::score_test::compileScore(actorMotion,invalid,c);});
    CharacterImportOptions raw;
    raw.stabilizeSleeves=raw.stabilizeWaist=raw.loadExpressionProfile=raw.stabilizeFootwear=raw.refineUnarticulatedHands=false;
    c.load(file,raw);
    require(c.morphNames().empty()&&c.morphRanges().empty()&&c.skinMatrices().size()==24,
            "raw import unexpectedly applied profile");
    reject([&]{studio::score_test::compileScore(actorMotion,json,c);});
}
}
int main(int argc,char** argv) {
    try {
        require(argc==2,"expression_tests ENGINE");
        const Path engine=argv[1];
        fixture(engine/"tests"/"character"/"morphs.gltf");
        missing(engine/"tests"/"character"/"morphs.gltf");
        for(auto entry:{"expressions.ir.json","expressions-companion.ir.json"})actor(engine,entry);
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
