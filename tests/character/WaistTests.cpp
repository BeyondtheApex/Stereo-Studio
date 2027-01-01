#include "Score.hpp"
#include "GarmentMeasure.hpp"

using namespace studio::test;
namespace {
// Auxiliary entries that are inactive must duplicate the original transforms
// exactly. Verifying the assignment verifies every vertex using those entries.
void unchanged(const Character& original,const Character& fitted,const std::vector<int>& alias) {
    for(size_t i=0;i<alias.size();++i) {
        require(alias[i]>=0,"unmapped auxiliary skin slot");
        require(original.skinMatrices()[alias[i]]==fitted.skinMatrices()[i],"neutral or gait matrix changed");
    }
}
std::vector<int> aliases(const Character& raw,const Character& fit) {
    std::vector<int> result(fit.skinMatrices().size(),-1);
    for(int i=0;i<int(raw.skinMatrices().size());++i)result[i]=i;
    require(raw.indices()==fit.indices(),"topology changed during waist correction");
    require(raw.vertices().size()==fit.vertices().size(),"vertex count changed");
    for(size_t i=0;i<raw.vertices().size();++i) {
        const auto& r=raw.vertices()[i];const auto& f=fit.vertices()[i];
        require(f.weights==r.weights&&f.position==r.position&&f.uv==r.uv&&f.normal==r.normal,"bind data changed");
        for(int k=0;k<4;++k)if(f.weights[k]>0) {
            auto& to=result.at(f.joints[k]);
            if(to<0)to=int(r.joints[k]);
            require(to==int(r.joints[k]),"ambiguous auxiliary matrix");
        }
    }
    return result;
}
void verify(const fs::path& root,bool companion,const Json& ir,const std::string& output) {
    const std::string name=companion?"companion":"studio";
    Character raw,fit;
    CharacterImportOptions options;options.stabilizeWaist=false;
    auto asset=root/"assets/characters"/(name+".glb");
    raw.load(asset,options);fit.load(asset);
    auto map=aliases(raw,fit);
    CharacterPose pose;pose.bindPose=true;
    raw.update(pose);fit.update(pose);
    unchanged(raw,fit,map);
    auto report=Animation::inspect(fit);
    require(report["waist"]["helpers"]==(companion?0:2),"automatic probe selected the wrong skin");
    Window window(raw);
    require(window.triangles.size()>14000,"anterior garment window unexpectedly small");
    std::cout<<name<<" triangles="<<window.triangles.size()
             <<" probe="<<report["waist"]["probeReversed"]<<"/"<<report["waist"]["probeTriangles"]<<" ";
    for(int clip:{0,1})for(int k=0;k<=240;++k) {
        CharacterPose q;q.clip=clip;q.time=k/240.f;
        raw.update(q);fit.update(q);
        unchanged(raw,fit,map);
    }
    Animation a,b;
    Animation::Resolve resolve=[&](const auto& path){return root/path;};
    studio::score_test::compileScore(a,ir,raw,resolve);studio::score_test::compileScore(b,ir,fit,resolve);
    size_t nRaw=0,nFit=0,peakRaw=0,peakFit=0;
    float worstRaw=0,worstFit=0,peakCorrection=0,speed=0;
    std::ofstream csv;
    if(!output.empty()) {
        csv.open(output+"-"+name+".csv");
        require(csv.good(),"cannot create diagnostic CSV");
        csv<<std::setprecision(10)<<"frame,t,raw_reverse,fit_reverse,raw_p99,fit_p99,correction_m,correction_mps,hips_x,hips_y,hips_z,elbow_x,elbow_y,elbow_z\n";
    }
    std::vector<vec3> previous(window.unique.size(),vec3(0));
    std::vector<Vertex> baseline;
    const auto frames=1+int(std::floor(ir.at("duration").get<double>()*30+1.e-6));
    for(int k=0;k<frames;++k) {
        CharacterPose q;q.time=k/30.f;
        controls(ir,q);
        a.update(raw,q);b.update(fit,q);
        if(k==0||companion)unchanged(raw,fit,map);
        for(size_t i=0;i<raw.skinMatrices().size();++i)
            require(raw.skinMatrices()[i]==fit.skinMatrices()[i],"primary skin or unrelated helper changed");
        auto before=window.measure(raw);
        baseline=window.data;
        auto after=window.measure(fit);
        nRaw+=before.reversed;nFit+=after.reversed;
        peakRaw=std::max(peakRaw,before.reversed);peakFit=std::max(peakFit,after.reversed);
        worstRaw=std::max(worstRaw,before.stretch99);worstFit=std::max(worstFit,after.stretch99);
        float maxTravel=0,maxRate=0;
        for(size_t j=0;j<baseline.size();++j) {
            auto correction=window.data[j].p-baseline[j].p;
            maxTravel=std::max(maxTravel,glm::length(correction));
            maxRate=std::max(maxRate,glm::distance(correction,previous[j])*30);
            previous[j]=correction;
        }
        peakCorrection=std::max(peakCorrection,maxTravel);
        speed=std::max(speed,maxRate);
        if(csv.is_open()) {
            csv<<k<<','<<q.time<<','<<before.reversed<<','<<after.reversed<<','<<before.stretch99<<','<<after.stretch99
               <<','<<maxTravel<<','<<maxRate;
            for(auto pt:{fit.pelvis(),fit.rightElbow()})csv<<','<<pt.x<<','<<pt.y<<','<<pt.z;
            csv<<"\n";
        }
    }
    std::cout<<"frames="<<frames<<" reversed="<<nRaw<<"->"<<nFit<<" peak="<<peakRaw<<"->"<<peakFit
             <<" max_p99_edge="<<worstRaw<<"->"<<worstFit<<" displacement_m="<<peakCorrection
             <<" correction_mps="<<speed<<" unchanged_gait=482\n";
    if(companion)require(peakCorrection==0&&nRaw==nFit,"unaffected avatar changed");
    else if(output.empty()) {
        require(nRaw>10000&&nFit*8<nRaw&&peakFit*4<peakRaw,"insufficient correction of inverted waist triangles");
        require(worstFit<2.f&&worstFit<worstRaw&&peakCorrection<.16f&&speed<1.4f,"excessive garment deformation");
    }
}
} // namespace

int main(int argc,char** argv) {
    try {
        require(argc==2||argc==4,"expected engine directory and optional IR file and CSV prefix");
        const fs::path root=argv[1];
        for(bool companion:{false,true}) {
            const fs::path fixture=argc==4?fs::path(argv[2]):
                root/"authoring/examples"/(companion?"locomotion-companion.ir.json":"locomotion.ir.json");
            verify(root,companion,Json::parse(std::ifstream(fixture)),argc==4?argv[3]:"");
        }
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
