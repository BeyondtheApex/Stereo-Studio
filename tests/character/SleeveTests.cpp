#include "Score.hpp"
#include "GarmentMeasure.hpp"

using namespace studio::test;
namespace {
using glm::vec4;
constexpr vec3 Y{0,1,0};
struct Summary {
    size_t before{},after{},peakBefore{},peakAfter{};
    float maxStretch{},fitStretch{},speed{},jump{};
    std::vector<vec3> previous;
    float level{};
    void sample(Window& mesh,const Character& raw,const Character& fit,int side,std::ofstream& csv) {
        auto l=mesh.measure(raw);
        std::vector<vec3> vertices;
        vertices.reserve(mesh.data.size());
        for(const auto& v:mesh.data)vertices.push_back(v.p);
        auto r=mesh.measure(fit);
        before+=l.reversed;after+=r.reversed;
        peakBefore=std::max(peakBefore,l.reversed);peakAfter=std::max(peakAfter,r.reversed);
        maxStretch=std::max(maxStretch,l.stretch99);fitStretch=std::max(fitStretch,r.stretch99);
        auto blend=fit.sleeveBlend()[side];
        require(blend>=0&&blend<=1,"sleeve blend outside unit interval");
        if(!previous.empty())jump=std::max(jump,std::abs(blend-level));
        level=blend;
        float maxDisplacement=0,maxRate=0;
        for(size_t i=0;i<vertices.size();++i) {
            auto delta=mesh.data[i].p-vertices[i];
            maxDisplacement=std::max(maxDisplacement,glm::length(delta));
            if(!previous.empty())maxRate=std::max(maxRate,glm::distance(delta,previous[i])*30);
            vertices[i]=delta;
        }
        previous.swap(vertices);
        speed=std::max(speed,maxRate);
        if(csv.is_open())csv<<','<<blend<<','<<l.reversed<<','<<r.reversed<<','<<l.stretch99<<','<<r.stretch99
                            <<','<<maxDisplacement<<','<<maxRate;
    }
    void report(const char* name) const {
        std::cout<<name<<" reversed="<<before<<"->"<<after<<" peak="<<peakBefore<<"->"<<peakAfter
                 <<" worst_p99="<<maxStretch<<"->"<<fitStretch<<" jump="<<jump<<" max_correction_mps="<<speed<<" ";
    }
};
void verifyRows(const Character& raw,const Character& fit) {
    require(raw.skinOverrides().empty()&&raw.indices()==fit.indices(),"raw mesh or connectivity changed");
    require(raw.skinMatrices()==fit.skinMatrices(),"rest palette changed");
    const auto& overrides=fit.skinOverrides();
    std::vector<bool> used(overrides.size());
    for(size_t i=0;i<fit.vertices().size();++i) {
        const auto& a=raw.vertices()[i];const auto& b=fit.vertices()[i];
        require(a.position==b.position&&a.normal==b.normal&&a.tangent==b.tangent&&a.weights==b.weights&&
                a.joints==b.joints&&vec3(a.uv)==vec3(b.uv),"base skin changed");
        require(raw.skinMatrix(i)==fit.skinMatrix(i),"natural standing pose changed");
        if(b.uv.w==0)continue;
        float id=std::abs(b.uv.w);
        require(id==std::floor(id)&&id>=1&&id<=float(overrides.size()),"bad actor-relative row index");
        used[size_t(id)-1]=true;
    }
    for(size_t i=0;i<overrides.size();++i) {
        const auto& row=overrides[i];
        require(used[i],"unused alternate skin");
        require(std::abs(glm::dot(row.weights,vec4(1))-1.f)<1.e-5f,"unnormalized skin override");
        for(int j=0;j<4;++j)
            require(row.joints[j]<fit.skinMatrices().size()&&row.weights[j]>=0,"bad joint index or weight");
    }
    bool rejected=false;
    try{(void)fit.skinMatrix(fit.vertices().size());}catch(const std::out_of_range&){rejected=true;}
    require(rejected,"out of bounds skin request accepted");
}
CharacterPose reach(int frame) {
    // A continuous gesture, mirrored and repeated while turning in world space.
    float t=frame/30.f;
    CharacterPose p;p.time=t;
    p.yaw=.75f*std::sin(.83f*t);
    p.feet={.17f*std::cos(t),.015f,-.38f};
    auto rotation=glm::angleAxis(p.yaw,Y);
    for(int i:{0,1}) {
        const float sign=i?1.f:-1.f;
        float phase=i?t-1.55f:t;
        float raised=glm::smoothstep(.25f,1.12f,phase)*(1-glm::smoothstep(2.24f,3.16f,phase));
        float weight=glm::smoothstep(0.f,.51f,phase)*(1-glm::smoothstep(2.77f,3.46f,phase));
        auto x=.35f+.095f*raised*std::sin(8.f*phase);
        vec3 target{sign*x,.92f+.72f*raised,.21f+.079f*std::sin(3.f*phase)};
        (i?p.leftTarget:p.rightTarget)=p.feet+rotation*target;
        (i?p.leftWeight:p.rightWeight)=weight;
        (i?p.leftRotation:p.rightRotation)=rotation*glm::angleAxis(.39f*std::sin(8.f*phase),vec3{0,0,1});
        (i?p.leftRotationWeight:p.rightRotationWeight)=raised;
    }
    return p;
}
void measureSleeves(const fs::path& root,bool other,const Json& ir,const std::string& output) {
    std::string name=other?"companion":"studio";
    auto file=root/"assets/characters"/(name+".glb");
    Character raw,fit;
    CharacterImportOptions options;options.stabilizeSleeves=false;
    raw.load(file,options);fit.load(file);
    verifyRows(raw,fit);
    const auto& rows=fit.skinOverrides();
    require(other?rows.empty():!rows.empty()&&rows.size()<fit.vertices().size()/3,"incorrect sleeve classification");
    CharacterPose bind;bind.bindPose=true;raw.update(bind);fit.update(bind);
    require(fit.sleeveBlend()==glm::vec2(0),"bind pose received a correction");
    Window right(raw,Window::Area::Right),left(raw,Window::Area::Left);
    require(right.triangles.size()>9000&&left.triangles.size()>9000,"not enough sleeve triangles");
    std::cout<<name<<" overrides="<<rows.size()<<" triangles="<<right.triangles.size()<<"/"<<left.triangles.size()
             <<" seams="<<right.seams.size()<<"/"<<left.seams.size()<<" ";
    const int frames=ir.empty()?156:1+int(std::floor(ir.at("duration").get<double>()*30+1.e-6));
    Animation a,b;
    if(!ir.empty()) {
        Animation::Resolve resolve=[&](const auto& path){return root/path;};
        studio::score_test::compileScore(a,ir,raw,resolve);studio::score_test::compileScore(b,ir,fit,resolve);
    }
    std::ofstream csv;
    if(!output.empty()) {
        csv.open(output+"-"+name+".csv");
        require(csv.good(),"cannot create sleeve diagnostics");
        csv<<std::setprecision(10)<<"frame,t,elbow_x,elbow_y,elbow_z";
        for(auto side:{"r","l"})for(auto key:{"blend","raw","fit","stretch","fit_stretch","correction_m","rate_mps"})
            csv<<','<<side<<'_'<<key;
        csv<<"\n";
    }
    Summary r,l;
    std::vector<glm::vec2> samples;
    auto update=[&](int k){
        CharacterPose p;
        if(ir.empty())p=reach(k);
        else replay(ir,k/30.,p);
        a.update(raw,p);b.update(fit,p);
    };
    for(int k=0;k<frames;++k) {
        update(k);
        require(raw.skinMatrices()==fit.skinMatrices(),"sleeve changed the skeleton");
        samples.push_back(fit.sleeveBlend());
        if(csv.is_open()){
            auto elbow=fit.rightElbow();
            csv<<k<<','<<k/30.<<','<<elbow.x<<','<<elbow.y<<','<<elbow.z;
        }
        r.sample(right,raw,fit,0,csv);l.sample(left,raw,fit,1,csv);
        if(csv.is_open())csv<<"\n";
    }
    for(int i=frames-1;i>=0;--i) {
        update(i);
        require(samples[i]==fit.sleeveBlend(),"history-dependent sleeve response");
    }
    r.report("right");l.report("left");std::cout<<"\n";
    if(other)require(r.speed==0&&l.speed==0&&r.before==r.after&&l.before==l.after,"unaffected rig changed");
    else if(ir.empty()) {
        require(r.after*5<r.before&&l.after*5<l.before,"armhole inversions not reduced");
        require(r.fitStretch<r.maxStretch&&l.fitStretch<l.maxStretch,"sleeve stretch did not improve");
        require(std::max(r.jump,l.jump)<.42f,"sleeve blend stepped between frames");
    }
}
} // namespace

int main(int argc,char** argv) {
    try {
        require(argc==2||argc==4,"expected source directory, optional station IR and output prefix");
        const auto ir=argc==4?Json::parse(std::ifstream(argv[2])):Json{};
        for(bool other:{false,true})measureSleeves(argv[1],other,ir,argc==4?argv[3]:"");
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
