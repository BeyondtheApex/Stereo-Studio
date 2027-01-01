#include "Score.hpp"
#include "GarmentMeasure.hpp"

namespace {
using namespace studio::test;
using Tri=std::array<uint32_t,3>;
struct Cell {
    float outer{-2};
    std::vector<Tri> body;
};
struct Position {
    vec3 a,b,c;
    vec3 low,high;
    Position(vec3 a,vec3 b,vec3 c):a(a),b(b),c(c),low(glm::min(a,glm::min(b,c))),high(glm::max(a,glm::max(b,c))) {}
    float projection(vec3 axis) const {
        return std::max({glm::dot(a,axis),glm::dot(b,axis),glm::dot(c,axis)});
    }
    // Separating axes for two triangles, including in-plane axes for coplanar edges.
    bool crosses(const Position& other) const {
        if(glm::any(glm::lessThan(high,other.low))||glm::any(glm::lessThan(other.high,low)))return false;
        const auto separated=[&](vec3 axis){
            return projection(axis)<-other.projection(-axis)||other.projection(axis)<-projection(-axis);
        };
        const vec3 n=glm::cross(b-a,c-a),m=glm::cross(other.b-other.a,other.c-other.a);
        if(separated(n)||separated(m))return false;
        for(vec3 e:{b-a,c-b,a-c}) {
            if(separated(glm::cross(n,e)))return false;
            for(vec3 f:{other.b-other.a,other.c-other.b,other.a-other.c})
                if(separated(glm::cross(e,f)))return false;
        }
        for(vec3 f:{other.b-other.a,other.c-other.b,other.a-other.c})
            if(separated(glm::cross(m,f)))return false;
        return true;
    }
};

struct Probe {
    static constexpr int n=144;
    std::vector<Cell> grid=std::vector<Cell>(n*n);
    std::vector<Tri> hands[2],body;
    std::vector<uint32_t> used;
    std::vector<vec3> position;
    int intersections{};
    explicit Probe(const Character& c) {
        // These two test fixtures share the glTF slot order. Include helper
        // slots so the tips and corrected waist are measured after skinning.
        auto info=Animation::inspect(c);
        require(info.at("skinSlots")==24&&info.at("auxiliarySlots").get<int>()>=18,
                "expected the bundled clothed character rigs");
        const auto thumbLeft=42+c.oppositionSlots(false);
        const auto waist=thumbLeft+c.oppositionSlots(true);
        const auto& indices=c.indices();
        const auto& vertices=c.vertices();
        position.resize(vertices.size());
        std::vector<bool> marked(vertices.size());
        for(size_t i=0;i<indices.size();i+=3) {
            Tri triangle{indices[i],indices[i+1],indices[i+2]};
            bool trunk=false;
            int hand=-1;
            for(auto v:triangle) {
                const auto j=vertices[v].joints.x;
                trunk|=j<=11||j>=waist;
                if(j>=42&&j<waist)hand=int(j>=thumbLeft);
                if(j==15||(j>=33&&j<42))hand=1;
                if(j==23||(j>=24&&j<33))hand=0;
            }
            if(trunk)body.push_back(triangle);
            else if(hand>=0)hands[hand].push_back(triangle);
            else continue;
            for(auto v:triangle)if(!marked[v]){marked[v]=true;used.push_back(v);}
        }
        require(hands[0].size()>3000&&hands[1].size()>3000&&body.size()>60000,"incomplete mesh selection");
    }

    Position surface(const Tri& t) const {
        return {position[t[0]],position[t[1]],position[t[2]]};
    }
    float sample(const Character& c) {
        auto toLocal=glm::angleAxis(-c.rootYaw(),vec3(0,1,0));
        auto origin=c.root();
        for(auto i:used)position[i]=toLocal*(vec3(c.skinMatrix(i)*c.vertices()[i].position)-origin);
        intersections=0;
        float gap=2;
        // Place triangle bounds into 1 cm vertical / depth cells. A positive
        // lateral gap rules out an intersection. Test the remaining candidates
        // on the original triangles and count each hand triangle once.
        auto coord=[](float x){return std::clamp(int(x*100),0,n-1);};
        for(int side=0;side<2;++side) {
            for(auto& cell:grid){cell.outer=-2;cell.body.clear();}
            for(bool hand:{false,true})for(const auto& tri:hand?hands[side]:body) {
                auto face=surface(tri);
                float x=hand?(side?face.low.x:-face.high.x):(side?face.high.x:-face.low.x);
                bool hit=false;
                int j0=coord(face.low.y-.27f),j1=coord(face.high.y-.27f);
                int k0=coord(face.low.z+.72f),k1=coord(face.high.z+.72f);
                for(int j=j0;j<=j1;++j)for(int k=k0;k<=k1;++k) {
                    auto& cell=grid[j*n+k];
                    if(!hand) {
                        cell.outer=std::max(cell.outer,x);
                        cell.body.push_back(tri);
                    } else {
                        gap=std::min(gap,x-cell.outer);
                        if(!hit&&x<=cell.outer)for(const auto& t:cell.body)
                            if(face.crosses(surface(t))){hit=true;break;}
                    }
                }
                if(hit)++intersections;
            }
        }
        return gap;
    }
};
int auditActor(const fs::path& base,const Json& ir,int hz,std::ostream* log=nullptr) {
    Character c;
    const auto path=studio::score_test::scoreAsset(ir).value();
    c.load(base/path);
    Animation motion;
    studio::score_test::compileScore(motion,ir,c,[&](const fs::path& clip){return base/clip;});
    Probe probe(c);
    const double duration=log?ir.at("duration").get<double>():3.97;
    int frames=int(std::floor(duration*hz))+1,hit=0,peak=0;
    float minimum=2;
    for(int i=0;i<frames;++i) {
        CharacterPose p;
        p.time=float(i)/hz;
        controls(ir,p);
        motion.update(c,p);
        auto gap=probe.sample(c);
        minimum=std::min(minimum,gap);
        peak=std::max(peak,probe.intersections);
        if(probe.intersections)++hit;
        if(log) {
            *log<<path<<','<<p.time<<','<<gap<<','<<probe.intersections;
            for(auto v:{c.rightHand(),c.leftHand()})*log<<','<<v.x<<','<<v.y<<','<<v.z;
            *log<<'\n';
        }
    }
    std::cout<<path<<" checked="<<frames<<" hz="<<hz<<" min_lateral_bound_m="<<minimum
             <<" intersections_frames="<<hit<<" peak_hand_triangles="<<peak<<"\n";
    return hit;
}
} // namespace

int main(int argc,char** argv) {
    try {
        require(argc==2||argc==5,"clearance_tests ENGINE [SCENE.ir.json TRACE.csv HZ]");
        fs::path base=argv[1];
        int issues=0;
        if(argc==2) {
            for(auto file:{"locomotion.ir.json","locomotion-companion.ir.json"})
                issues+=auditActor(base,Json::parse(std::ifstream(base/"authoring"/"examples"/file)),20);
        } else {
            int hz=std::stoi(argv[4]);
            require(hz>0&&hz<=240,"invalid audit sample rate");
            auto ir=Json::parse(std::ifstream(argv[2]));
            std::ofstream log(argv[3]);
            require(log.good(),"cannot open CSV trace");
            log<<"asset,time_s,lateral_bound_m,hand_triangles,right_x,right_y,right_z,left_x,left_y,left_z\n"
               <<std::setprecision(9);
            issues+=auditActor(base,ir,hz,&log);
            if(ir.contains("cast"))for(const auto& role:ir.at("cast").at("roles"))issues+=auditActor(base,role,hz,&log);
        }
        require(issues==0,"hand triangles hit the body during replay");
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
