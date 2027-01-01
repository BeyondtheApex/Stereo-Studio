#include "Score.hpp"
#include "GarmentMeasure.hpp"
#include <limits>

namespace {
using namespace studio::test;
using V=glm::dvec3;
using glm::cross;
using glm::dot;
double length2(V x){return dot(x,x);}
double sat(double x){return std::clamp(x,0.,1.);}

struct Bounds {
    V low{1.e20},high{-1.e20};
    void add(V p){low=glm::min(low,p);high=glm::max(high,p);}
    void add(const Bounds& b){add(b.low);add(b.high);}
    double gap2(const Bounds& b) const {
        return length2(glm::max(V(0),glm::max(low-b.high,b.low-high)));
    }
};

struct Closest {
    double distance2{std::numeric_limits<double>::infinity()};
    V a{},b{};
    size_t touching{};
    void attempt(V x,V y) {
        const auto d=length2(x-y);
        if(d<distance2){distance2=d;a=x;b=y;}
    }
    void segments(V p,V u,V q,V v) {
        const V r=p-q;
        const auto a=dot(u,u),b=dot(u,v),c=dot(v,v),g=dot(u,r),f=dot(v,r);
        const double det=a*c-b*b;
        double s=det>1.e-14*a*c?sat((b*f-c*g)/det):0.;
        double t=(s*b+f)/c;
        if(t<0){t=0;s=sat(-g/a);}
        if(t>1){t=1;s=sat((b-g)/a);}
        attempt(p+s*u,q+t*v);
    }
};

struct Triangle {
    V p[3]{},normal{};
    Bounds box;
    Triangle()=default;
    Triangle(V a,V b,V c):p{a,b,c},normal(cross(b-a,c-a)) {
        box.add(a);box.add(b);box.add(c);
    }
    V edge(int i) const {return p[(i+1)%3]-p[i];}
    double high(V axis) const {return std::max({dot(axis,p[0]),dot(axis,p[1]),dot(axis,p[2])});}
    bool overlaps(const Triangle& t) const {
        auto apart=[&](V n){return high(n)<-t.high(-n)||t.high(n)<-high(-n);};
        if(apart(normal)||apart(t.normal))return false;
        // In-plane axes also separate disjoint coplanar triangles.
        for(int i=0;i<3;++i) {
            if(apart(cross(normal,edge(i)))||apart(cross(t.normal,t.edge(i))))return false;
            for(int j=0;j<3;++j)if(apart(cross(edge(i),t.edge(j))))return false;
        }
        return true;
    }
    void facePoint(V v,bool flip,Closest& best) const {
        for(int i=0;i<3;++i)if(dot(cross(edge(i),v-p[i]),normal)<0)return;
        const auto projected=v-normal*(dot(normal,v-p[0])/length2(normal));
        if(flip)best.attempt(v,projected);else best.attempt(projected,v);
    }
    void measure(const Triangle& other,Closest& best) const {
        const double bound=box.gap2(other.box);
        if(bound>best.distance2||length2(normal)<1.e-32||length2(other.normal)<1.e-32)return;
        if(bound==0&&overlaps(other)) {
            ++best.touching;
            best.distance2=0;
            return;
        }
        if(best.touching)return;
        // Minimum over both vertex/face directions and all nine edge pairs.
        for(int i=0;i<3;++i) {
            facePoint(other.p[i],false,best);
            other.facePoint(p[i],true,best);
            for(int j=0;j<3;++j)best.segments(p[i],edge(i),other.p[j],other.edge(j));
        }
    }
};

struct Hierarchy {
    struct Node {
        Bounds box;
        size_t begin{},end{},a{},b{};
    };
    std::vector<Node> nodes;
    std::vector<size_t> order;
    std::vector<Triangle> faces;

    size_t build(size_t begin,size_t end) {
        auto id=nodes.size();
        auto& node=nodes.emplace_back();
        node.begin=begin;node.end=end;
        for(auto i=begin;i<end;++i)node.box.add(faces[order[i]].box);
        if(end-begin>5) {
            auto extent=node.box.high-node.box.low;
            int axis=extent.x>extent.y?0:1;
            if(extent.z>extent[axis])axis=2;
            auto center=[&](size_t i){return faces[i].box.low[axis]+faces[i].box.high[axis];};
            auto mid=begin+(end-begin)/2;
            std::nth_element(order.begin()+begin,order.begin()+mid,order.begin()+end,
                             [&](size_t i,size_t j){return center(i)<center(j);});
            const auto a=build(begin,mid),b=build(mid,end);
            nodes[id].a=a;nodes[id].b=b;
        }
        return id;
    }
    void refit() {
        if(nodes.empty()) {
            require(!faces.empty(),"empty hand surface");
            order.resize(faces.size());
            std::iota(order.begin(),order.end(),size_t(0));
            build(0,order.size());
            return;
        }
        for(size_t i=nodes.size();i-->0;) {
            auto& node=nodes[i];node.box={};
            if(node.a){node.box.add(nodes[node.a].box);node.box.add(nodes[node.b].box);}
            else for(auto j=node.begin;j<node.end;++j)node.box.add(faces[order[j]].box);
        }
    }
    void visit(const Hierarchy& other,Closest& best,size_t i=0,size_t j=0) const {
        const auto& a=nodes[i];const auto& b=other.nodes[j];
        if(a.box.gap2(b.box)>best.distance2)return;
        if(!a.a&&!b.a) {
            for(auto x=a.begin;x<a.end;++x)for(auto y=b.begin;y<b.end;++y)
                faces[order[x]].measure(other.faces[other.order[y]],best);
        } else if(a.a&&(!b.a||a.end-a.begin>=b.end-b.begin)) {
            const bool first=nodes[a.a].box.gap2(b.box)<nodes[a.b].box.gap2(b.box);
            visit(other,best,first?a.a:a.b,j);
            visit(other,best,first?a.b:a.a,j);
        } else {
            const bool first=other.nodes[b.a].box.gap2(a.box)<other.nodes[b.b].box.gap2(a.box);
            visit(other,best,i,first?b.a:b.b);
            visit(other,best,i,first?b.b:b.a);
        }
    }
};
struct Surface {
    bool left{};
    std::vector<glm::uvec3> indices;
    std::vector<uint32_t> sources;
    std::vector<V> points;
    Hierarchy tree;
    V center{},forward{};
    void bind(const Character& c,bool hand) {
        left=hand;
        indices=c.handTriangles(hand);
        require(!indices.empty(),"no weighted triangles found for that hand");
        std::vector<int> map(c.vertices().size(),-1);
        for(auto& face:indices)for(int j=0;j<3;++j) {
            auto& slot=map.at(face[j]);
            if(slot<0){slot=int(sources.size());sources.push_back(face[j]);}
            face[j]=uint32_t(slot);
        }
        points.resize(sources.size());
        tree.faces.resize(indices.size());
    }
    void sample(const Character& c) {
        center=V(left?c.leftHand():c.rightHand());
        const auto rotation=left?c.leftPalmRotation():c.rightPalmRotation();
        forward=V(rotation*vec3(0,1,0));
        const auto& rows=c.morphRanges();
        const auto& deltas=c.morphDeltas();
        const auto& weights=c.morphWeights();
        for(size_t j=0;j<sources.size();++j) {
            auto i=sources[j];
            vec3 p(c.vertices()[i].position);
            if(!rows.empty())for(uint32_t k=0;k<rows[i].y;++k) {
                const auto& delta=deltas[rows[i].x+k].position;
                p+=vec3(delta)*weights[size_t(delta.w)];
            }
            points[j]=V(c.skinMatrix(i)*glm::vec4(p,1));
        }
        for(size_t i=0;i<indices.size();++i) {
            const auto& t=indices[i];
            tree.faces[i]={points[t.x],points[t.y],points[t.z]};
        }
        tree.refit();
    }
};
Closest compare(const Surface& a,const Surface& b) {
    Closest best;
    a.tree.visit(b.tree,best);
    require(std::isfinite(best.distance2),"no nondegenerate triangles");
    return best;
}
const Json& role(const Json& root,std::string_view name) {
    if(name=="$lead")return root;
    if(root.contains("cast"))for(const auto& r:root.at("cast").at("roles"))
        if(r.at("name").get_ref<const std::string&>()==name)return r;
    throw std::runtime_error("unknown actor");
}
struct Performer {
    Character actor;
    Animation motion;
    Surface hand;
    const Json& ir;
    Performer(const fs::path& base,const Json& ir,std::string_view side,const Performer* previous=nullptr):ir(ir) {
        require(side=="left"||side=="right","expected left or right");
        const auto asset=studio::score_test::scoreAsset(ir);
        require(asset.has_value(),"missing skeleton asset");
        if(previous&&studio::score_test::scoreAsset(previous->ir)==asset)actor=previous->actor.instance();
        else actor.load(base / *asset);
        studio::score_test::compileScore(motion,ir,actor,[&](const fs::path& path){return base/path;});
        hand.bind(actor,side=="left");
    }
    void sample(double t) {
        CharacterPose p;
        p.time=float(t);
        controls(ir,p);
        motion.update(actor,p);
        hand.sample(actor);
    }
};

void fixtures(const fs::path& base) {
    const Triangle flat({0,0,0},{1,0,0},{0,1,0});
    auto check=[&](const Triangle& t,double d,bool hit) {
        Closest result;
        flat.measure(t,result);
        require(result.touching==size_t(hit)&&std::abs(std::sqrt(result.distance2)-d)<1.e-11,
                "triangle witness disagrees with analytic distance");
    };
    check({{.1,.1,.031},{.2,.2,.1},{.1,.4,.2}},.031,false);
    check({{.5,-.5,.2},{.5,.5,.2},{.6,-.5,.32}},.2,false);
    check({{.2,.4,-.1},{.3,.4,.1},{.2,.5,.1}},0,true);
    check({{.9,.9,0},{1,.8,0},{1,1,0}},std::sqrt(.32),false);
    check({{.2,.2,0},{.4,.2,0},{.4,.4,0}},0,true);
    for(auto name:{"studio.glb","companion.glb"}) {
        Character a;a.load(base/"assets"/"characters"/name);
        auto b=a.instance();
        Surface x,y;x.bind(a,true);y.bind(b,true);
        require(x.indices==y.indices&&x.sources==y.sources,"mesh changed across instances");
        CharacterPose p;
        a.update(p);x.sample(a);
        double lower=0,upper=0;
        for(double dx:{.28,.08,.012,.33}) {
            p.feet={float(dx),0,0};
            b.update(p);y.sample(b);
            auto d=compare(x,y);
            if(dx==.012)require(d.touching>0,"failed to detect intersecting fingers");
            if(dx==.28)lower=std::sqrt(d.distance2);
            if(dx==.33)upper=std::sqrt(d.distance2);
        }
        require(lower>.08&&upper>lower+.025,"separated hands had an invalid distance");
        std::cout<<name<<" triangles="<<x.indices.size()<<" gap_m="<<lower<<".."<<upper<<'\n';
    }
}
} // namespace
int main(int argc,char** argv) {
    try {
        if(argc==2){fixtures(argv[1]);return 0;}
        require(argc==11,"hand_contact_tests ENGINE SCENE ACTOR SIDE ACTOR SIDE START END HZ TRACE.csv");
        fs::path base=argv[1];
        auto ir=Json::parse(std::ifstream(argv[2]));
        require(std::string_view(argv[3])!=argv[5]||std::string_view(argv[4])!=argv[6],"choose two different hands");
        Performer a(base,role(ir,argv[3]),argv[4]),b(base,role(ir,argv[5]),argv[6],&a);
        double start=std::stod(argv[7]),end=std::stod(argv[8]);
        int hz=std::stoi(argv[9]);
        require(start>=0&&end>=start&&end<=ir.at("duration").get<double>()&&hz>=1&&hz<=2000,
                "invalid time interval or sample rate");
        std::ofstream trace(argv[10]);
        require(trace.good(),"cannot open hand report");
        trace<<"time_s,gap_mm,intersecting_pairs,a_longitudinal_mm,b_longitudinal_mm,"
               "a_x,a_y,a_z,b_x,b_y,b_z\n"<<std::setprecision(10);
        size_t hits=0,count=0;
        double minimum=1.e20,when=start;
        for(size_t i=0;;++i) {
            double t=std::min(end,start+double(i)/hz);
            a.sample(t);b.sample(t);
            const auto r=compare(a.hand,b.hand);
            const double mm=1000*std::sqrt(r.distance2);
            if(mm<minimum){minimum=mm;when=t;}
            if(r.touching)++hits;
            trace<<t<<','<<mm<<','<<r.touching;
            if(r.touching)trace<<",,,,,,,,";
            else {
                trace<<','<<1000*dot(r.a-a.hand.center,a.hand.forward)
                     <<','<<1000*dot(r.b-b.hand.center,b.hand.forward);
                for(auto v:{r.a,r.b})trace<<','<<v.x<<','<<v.y<<','<<v.z;
            }
            trace<<'\n';
            ++count;
            if(t>=end)break;
        }
        require(trace.good(),"failed writing trace");
        std::cout<<"samples="<<count<<" minimum_gap_mm="<<minimum<<" time_s="<<when
                 <<" intersecting_samples="<<hits<<'\n';
        return hits?2:0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
