#include "character/Character.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>

namespace {
using namespace studio;
using glm::uvec3;
using glm::vec3;
void check(bool ok,const char* message){
    if(!ok)throw std::runtime_error(message);
}
using Edge=std::pair<uint32_t,uint32_t>;
using Face=std::array<uint32_t,3>;
struct Incidence {int count{},balance{};};
struct Patch {uvec3 original,child;};
struct Audit{
    std::vector<Patch> patches;
    std::map<uint32_t,Edge> midpoints;
    size_t source{};
    bool left{};
    float rest{},peak{},ratio{},shortest{1};
    std::vector<vec3> positions;
    std::vector<int> cached;
    int folded{},coarse{},fixed{},fail{},strong{},cases{};
    Audit(const Character& raw,const Character& actor,bool side):source(raw.vertices().size()),left(side){
        positions.resize(actor.vertices().size());
        cached.resize(positions.size(),-1);
        std::map<Edge,Incidence> old,current;
        std::map<Face,uvec3> parents;
        std::map<uint32_t,std::set<uint32_t>> adjacent;
        std::vector<bool> nails(actor.vertices().size());
        for(auto part:actor.primitives())if(actor.materials().at(part.material).kind==CharacterMaterial::Kind::Nail)
            for(uint32_t i=0;i<part.indexCount;++i)nails.at(actor.indices()[part.firstIndex+i])=true;
        auto count=[&](auto& edges,uvec3 t){
            for(int j=0;j<3;++j){
                auto a=t[j],b=t[(j+1)%3];
                auto& e=edges[std::minmax(a,b)];
                ++e.count;
                e.balance+=a<b?1:-1;
                if(a<b&&b>=source)adjacent[b].insert(a);
                if(b<a&&a>=source)adjacent[a].insert(b);
            }
        };
        for(auto t:raw.handTriangles(left)){
            Face ids{t.x,t.y,t.z};
            std::ranges::sort(ids);
            parents[ids]=t;
            count(old,t);
        }
        const auto mesh=actor.handTriangles(left);
        for(auto t:mesh)if(!nails[t.x])count(current,t);
        size_t missing=0;
        for(auto [edge,e]:old){
            auto it=current.find(edge);
            if(it==current.end()){
                check(e.count==2&&!e.balance,"split open boundary or texture seam");
                ++missing;
            }else{
                check(e.count==it->second.count&&e.balance==it->second.balance,"changed source edge");
            }
        }
        for(auto [edge,e]:current){
            if(edge.second>=source)check(e.count==2&&!e.balance,"unpaired new edge");
            else check(old.contains(edge),"new edge between unrelated source vertices");
        }
        check(missing>180,"too few shared midpoints");
        const auto& verts=actor.vertices();
        // Recover shared edges from the newest split vertices first. An
        // earlier midpoint can be separated from its parents by another
        // split, but the last split always connects to both endpoints.
        std::set<Edge> split;
        for(auto it=adjacent.rbegin();it!=adjacent.rend();++it){
            auto& [m,neighbours]=*it;
            auto& v=verts.at(m);
            check(std::abs(glm::dot(v.weights,glm::vec4(1))-1)<.00001f,"weight normalization");
            check(glm::dot(vec3(v.normal),vec3(v.normal))>.99f&&
                  std::abs(glm::dot(vec3(v.normal),vec3(v.tangent)))<.001f,"bad tangent frame");
            check(actor.morphRanges().empty()||!actor.morphRanges().at(m).y,"unexpected new blendshape");
            float closest=100;
            for(auto a:neighbours)for(auto b:neighbours){
                if(a>=b||current.contains({a,b})||(b<source&&!old.contains({a,b})))continue;
                if(v.uv!=.5f*(verts[a].uv+verts[b].uv))continue;
                float cost=glm::distance(v.position,.5f*(verts[a].position+verts[b].position));
                // Quantized UVs can coincide. Prefer a known source edge
                // over a new diagonal if both share the requested UV.
                if(b>=source)cost+=1;
                if(cost<closest){closest=cost;midpoints[m]={a,b};}
            }
            check(midpoints.contains(m),"midpoint detached from edge or wrong UV");
            auto [a,b]=midpoints.at(m);
            if(b>=source)adjacent[b].insert(a);
            else split.insert({a,b});
        }
        check(split.size()==missing,"lost edge in subdivision");
        auto sourceFace=[&](auto& self,uint32_t id,std::set<uint32_t>& group)->void{
            if(id<source)group.insert(id);
            else{
                auto [a,b]=midpoints.at(id);
                self(self,a,group);
                self(self,b,group);
            }
        };
        for(auto t:mesh){
            if(nails[t.x]||(t.x<source&&t.y<source&&t.z<source))continue;
            std::set<uint32_t> group;
            for(int j=0;j<3;++j)sourceFace(sourceFace,t[j],group);
            check(group.size()==3,"new triangle crosses source faces");
            Face ids{};
            std::ranges::copy(group,ids.begin());
            patches.push_back({parents.at(ids),t});
        }
    }
    void sample(const Character& actor,int k){
        auto point=[&](uint32_t id){
            if(cached[id]!=k){
                cached[id]=k;
                positions[id]=1000.f*actor.surfacePoint(id);
            }
            return positions[id];
        };
        for(auto [m,e]:midpoints){
            auto a=point(e.first),b=point(e.second),c=point(m);
            const float delta=glm::distance(c,.5f*(a+b));
            const float length=glm::distance(a,b);
            const float part=std::max(glm::distance(a,c),glm::distance(b,c));
            check(std::isfinite(delta),"invalid midpoint");
            if(k==0){
                rest=std::max(rest,delta);
                if(delta>.12f)++strong;
                if(length>7)++coarse;
                if(length>7&&part<length*.72f)++fixed;
            }
            peak=std::max(peak,delta);
            if(length>1)ratio=std::max(ratio,part/length);
        }
        auto cross=[&](uvec3 t){return glm::cross(point(t.y)-point(t.x),point(t.z)-point(t.x));};
        for(auto [parent,child]:patches){
            const auto a=cross(parent),b=cross(child);
            const float dot=glm::dot(a,b),aa=glm::dot(a,a);
            if(dot<=0)++folded;
            if(dot<.005f*aa)++fail;
            if(aa>.01f)shortest=std::min(shortest,dot/aa);
            ++cases;
        }
    }
    void report()const{
        std::cout<<"left="<<left<<" vertices="<<midpoints.size()<<" affected="<<patches.size()
                 <<" checks="<<cases<<" reverse="<<folded<<" thin="<<fail<<" shortest="<<shortest
                 <<" rest="<<rest<<" peak="<<peak<<" ratio="<<ratio<<" coarse="<<fixed<<"/"<<coarse
                 <<" curved="<<strong<<'\n';
        check(cases>50000&&coarse>=24&&coarse==fixed&&strong>=18,
              "coarse hand edges did not receive curved detail");
        check(!folded&&!fail&&shortest>.01f,"new triangle folded against source face");
        check(rest<.75f&&peak<1.6f&&ratio<.75f,"new edge exceeds deformation envelope");
    }
};
void verify(const std::filesystem::path& path,bool stabilize){
    Character raw,actor;
    CharacterImportOptions opt;
    opt.stabilizeHandSkin=stabilize;
    raw.load(path,opt);
    opt.refineHandDetail=true;
    actor.load(path,opt);
    std::cout<<path.filename().string()<<" stabilized="<<stabilize<<'\n';
    Audit right(raw,actor,false),left(raw,actor,true);
    uint32_t state=78495;
    for(int i=0;i<=150;++i){
        CharacterPose p;
        const float grip=float(i%13)/12;
        p.leftGrip=p.rightGrip=grip;
        if(i>=39){
            for(auto& value:p.leftFingers){
                state=state*1664525u+1013904223u;
                value=float(state>>8)/16777216.f;
            }
            p.rightFingers=p.leftFingers;
        }else if(i>=26){
            const float t=float(i-26)/12;
            p.leftFingers=p.rightFingers={t,1-t,t,1-t,t};
        }else if(i>=13){
            for(int sign:{-1,1}){
                auto& thumb=sign<0?p.leftThumb:p.rightThumb;
                auto a=vec3(1.49f-.46f*grip,sign*(.29f-.29f*grip),sign*(-.9f+1.98f*grip));
                thumb={glm::angleAxis(glm::length(a),glm::normalize(a)),1,.7f};
            }
        }
        actor.update(p);
        left.sample(actor,i);
        right.sample(actor,i);
    }
    right.report();
    left.report();
}
}
int main(int argc,char** argv)try{
    check(argc==2,"missing assets directory");
    const std::filesystem::path root(argv[1]);
    for(auto model:{"studio.glb","companion.glb"})for(bool stabilize:{false,true})verify(root/model,stabilize);
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
