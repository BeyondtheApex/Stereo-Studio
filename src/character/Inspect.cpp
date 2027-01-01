#include "Animation.hpp"
#include <algorithm>
#include <iostream>
#include <string_view>

namespace {
// Estimate the neutral seat height from the skinned garment. This path runs
// only when exporting metadata, never during a frame or asset hot reload.
float seatBaseline(studio::Character& c) {
    if(!c.leftLeg().available||!c.rightLeg().available)return 0;
    const auto& vertices=c.vertices();
    auto sample=[&](size_t index) {
        const auto& v=vertices[index];
        glm::vec3 value{};
        for(int j=0;j<4;++j) if(v.weights[j]>0)
            value+=glm::vec3(c.skinMatrices()[v.joints[j]]*v.position)*v.weights[j];
        return value;
    };
    std::vector<size_t> support;
    studio::CharacterPose p;
    p.bindPose=true;c.update(p);
    for(size_t i=0;i<vertices.size();++i) {
        auto v=sample(i);
        if(std::abs(v.x)<.20f&&v.y>.69f&&v.y<1.08f)support.push_back(i);
    }
    if(support.size()<16)return 0;
    p.bindPose=false;
    for(int sign:{-1,1}) {
        auto& f=sign<0?p.rightFoot:p.leftFoot;
        f.plant=true;f.position={sign*.102f,0,.025f};
        f.rotation=glm::angleAxis(sign*.095f,glm::vec3{0,1,0});
    }
    float drop=.29f;
    for(int pass=0;pass<3;++pass) {
        p.pelvisOffset={0,-.008f-drop,-.32f};
        c.update(p);
        float y=2;
        for(auto i:support) {
            auto v=sample(i);
            if(std::abs(v.x)<.20f&&std::abs(v.z+.32f)<.20f)y=std::min(y,v.y);
        }
        drop+=y-.44f;
        if(drop<.18f||drop>.475f)return 0;
    }
    return drop+.44f;
}

// Estimate hand-to-clothing clearance near the hips. A second pose separates
// vertices driven by either hand from the lower torso, including helper bones.
// Distances are measured at the same 1.72 m reference height as choreography.
std::optional<float> handClearance(studio::Character& actor) {
    if(!actor.leftArmAvailable()||!actor.rightArmAvailable())return {};
    studio::CharacterPose p;
    p.leftGrip=p.rightGrip=.15f;
    p.pelvisOffset.y=-.008f;
    for(int sign:{-1,1}) {
        auto& f=sign<0?p.rightFoot:p.leftFoot;
        f.plant=true;f.position={sign*.102f,0,.025f};
        f.rotation=glm::angleAxis(sign*.095f,glm::vec3{0,1,0});
    }
    actor.update(p);
    const auto left=actor.leftHand(),right=actor.rightHand();
    if(left.x<.08f||right.x>-.08f)return {};
    auto position=[&](size_t i) {
        return glm::vec3(actor.skinMatrix(i)*actor.vertices()[i].position);
    };
    struct Sample {size_t vertex;glm::vec3 rest;};
    std::vector<Sample> samples;
    for(size_t i=0;i<actor.vertices().size();++i) {
        auto point=position(i);
        auto y=point.x>0?left.y:right.y;
        if(point.y>y-.17f&&point.y<y+.11f)samples.push_back({i,point});
    }
    p.leftTarget=left+glm::vec3(.22f,.21f,.1f);
    p.rightTarget=right+glm::vec3(-.22f,.21f,.1f);
    p.rightWeight=p.leftWeight=1;
    actor.update(p);
    constexpr int rows=96,cols=64;
    struct Cell {float body{},hand{2};};
    std::vector<Cell> grid(2*rows*cols);
    auto index=[](int side,int y,int z){return (side*rows+y)*cols+z;};
    for(const auto& s:samples) {
        const auto& v=s.rest;
        const int side=v.x>0;
        if(v.y<0||v.y>=1.91f||std::abs(v.z)>=.63f)continue;
        const int y=int(v.y*50),z=int((v.z+.64f)*50);
        auto& cell=grid[index(side,y,z)];
        const auto motion=glm::distance(v,position(s.vertex));
        const auto radius=std::abs(v.x);
        if(motion>.125f)cell.hand=std::min(cell.hand,radius);
        else if(motion<.004f)cell.body=std::max(cell.body,radius);
    }
    float gap=2;
    for(const auto& cell:grid)if(cell.body>0&&cell.hand<2)gap=std::min(gap,cell.hand-cell.body);
    if(gap<-.1f||gap>.20f)return {};
    return gap;
}
}

#ifdef _WIN32
int wmain(int argc,wchar_t** wide) {
    std::vector<std::u8string> args;
    std::vector<char*> argv;
    for(int i=0;i<argc;++i)args.push_back(std::filesystem::path(wide[i]).u8string());
    for(auto& arg:args)argv.push_back(reinterpret_cast<char*>(arg.data()));
#else
int main(int argc,char** argv) {
#endif
    bool types=false,motions=false;
    const char* source=nullptr;
    for(int i=1;i<argc;++i) {
        const std::string_view arg=argv[i];
        if(arg=="--types"&&!types)types=true;
        else if(arg=="--motions"&&!motions)motions=true;
        else if(arg.starts_with("--")||source){source=nullptr;break;}
        else source=argv[i];
    }
    if(!source) {
        std::cerr<<"usage: studio_inspect [--motions] [--types] FILE.glb|FILE.gltf\n";
        return 2;
    }
    try {
        if(motions) {
            auto info=studio::Animation::inspectMotion(std::filesystem::u8path(source));
            if(types) {
                auto joints=nlohmann::json::array();
                for(const auto& item:info["joints"])if(item["name"]!="")joints.push_back(item["name"]);
                auto desc=nlohmann::json{{"asset",source},{"joints",joints},{"clips",info["clips"]}};
                std::cout<<"export const source = "<<desc.dump(2)<<" as const\n";
            } else std::cout<<info.dump(2)<<'\n';
            return 0;
        }
        studio::Character c;
        c.load(std::filesystem::u8path(source));
        auto info=studio::Animation::inspect(c);
        const auto gap=handClearance(c);
        if(gap)info["handClearance"]=*gap;
        const auto seat=seatBaseline(c);
        if(seat>0)info["seatBaseline"]=seat;
        if(types) {
            auto rig=nlohmann::json::object();
            rig["asset"]=source;
            rig["joints"]=nlohmann::json::array();
            rig["rest"]=nlohmann::json::object();
            for(auto& item:info["joints"]) {
                const auto& name=item["name"].get_ref<const std::string&>();
                if(name.empty())continue;
                rig["joints"].push_back(name);
                rig["rest"][name]={{"rotation",item["rotation"]},{"basis",item["basis"]}};
            }
            rig["skin"]=info["skin"];
            rig["height"]=info["height"];
            if(gap)rig["handClearance"]=*gap;
            if(seat>0)rig["seatBaseline"]=seat;
            rig["leftLeg"]=info["leftLeg"];
            rig["rightLeg"]=info["rightLeg"];
            rig["clips"]=info["clips"];
            rig["morphs"]=info["morphs"];
            std::cout<<"export const rig = "<<rig.dump(2)<<" as const\n";
        } else std::cout<<info.dump(2)<<'\n';
        return 0;
    } catch(const std::exception& e) {
        std::cerr<<e.what()<<'\n';
        return 1;
    }
}
