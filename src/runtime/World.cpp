#include "World.hpp"
#include "contracts/Vector.hpp"
#include "contracts/generated/Outputs.hpp"
#include <algorithm>
#include <cmath>
#include <set>
#include <type_traits>

namespace studio {
namespace {
using glm::vec3;using glm::vec4;
float paintId(wire::Finish id){
    using enum wire::Finish;
    switch(id){
        case Matte:return 0;case Wood:return 1;case Metal:return 2;case Emissive:return 3;
        case Ceramic:return 5;case Leaf:return 6;case Inlaid:return 10;
    }
    throw std::runtime_error("Unknown finish");
}
void physical(World& w,const wire::PhysicsInput& input){
    w.requireHost=input.readback==wire::PhysicsReadback::Host;
    auto& c=w.physics;
    c.enableTable=input.table.has_value();
    c.enableHand=input.hand.has_value();
    c.enableProp=input.prop.has_value();
    if(const auto& d=input.table){
        c.tableTop=d->top;c.tableCenter=vectorOf(d->center);c.tableHalfExtent=vectorOf(d->half);
    }
    if(const auto& b=input.prop){
        c.propStart=vectorOf(b->at);c.propRadius=b->radius;
        w.color=vectorOf(b->color);w.propPaint=paintId(b->finish);
    }
    if(const auto& b=input.hand){
        if(const auto& p=b->pressure){
            ensure(c.enableProp&&c.propRadius>=.015f,"Hand pressure requires a prop of radius at least 15 mm");
            w.pressure=World::Pressure{p->preload,p->strength};
        }
        c.handStart=vectorOf(b->at);c.handRadius=b->radius;
    }
    if(const auto& pad=input.pad){c.enablePad=pad->enabled;c.padCenter=vectorOf(pad->center);}
    if(const auto& fluid=input.fluid){c.enableFluid=fluid->enabled;c.fluidCenter=vectorOf(fluid->center);}
}
struct BatchSize {
    size_t vertices{},triangles{};
    void append(size_t v,size_t t){
        vertices+=v;triangles+=t;
        ensure(vertices<4000000&&triangles<6000000,"Static batch exceeds staging limit");
    }
};
void shape(Instance& a,wire::WorldShape& input,BatchSize& budget){
    std::visit([&]<class T>(T& g){
        if constexpr(std::is_same_v<T,wire::BoxShape>){
            a.kind=Instance::Box;a.dimensions=vectorOf(g.size);
            budget.append(24,12);
        }else if constexpr(std::is_same_v<T,wire::SphereShape>){
            a.kind=Instance::Sphere;a.dimensions=vectorOf(g.radii);a.sides=g.sides;
            budget.append((a.sides+1)*(a.sides+1),2*a.sides*a.sides);
        }else if constexpr(std::is_same_v<T,wire::TubeShape>){
            a.kind=Instance::Tube;a.dimensions=vectorOf(g.end)-a.center;a.sides=g.sides;
            ensure(glm::length(a.dimensions)>1.e-6f,"Tube of zero length");
            a.radii=vectorOf(g.radii);a.caps=g.caps;
            budget.append(a.sides*10,a.sides*4);
        }else{
            static_assert(std::is_same_v<T,wire::MeshShape>);
            a.kind=Instance::Mesh;
            ensure(g.indices.size()%3==0,"Malformed mesh");
            budget.append(g.vertices.size(),g.indices.size()/3);
            ensure(std::ranges::all_of(g.indices,[&](auto i){return i<g.vertices.size();}),"Invalid world index");
            a.vertices.reserve(g.vertices.size());
            for(const auto& x:g.vertices)a.vertices.push_back(vectorOf(x));
            a.indices=std::move(g.indices);
        }
    },input.value);
}
bool dynamicBody(const World& w,uint32_t id,std::string_view name){
    return id<w.names.size()&&w.names[id]==name&&
        (id?w.instances[id-1].object>=3&&!w.instances[id-1].relative:w.physics.enableProp);
}
void scenery(World& w,std::vector<wire::WorldInstance>& list){
    std::set<std::string> names;
    uint32_t dynamic=0;
    BatchSize budget;
    w.instances.reserve(list.size());w.names.reserve(list.size()+1);
    w.names.push_back("$prop");
    for(auto& j:list){
        const auto& name=j.name;
        ensure(name.size()<=96&&name!="$prop"&&name!="$hand"&&names.insert(name).second,"Invalid or duplicate world name");
        auto& a=w.instances.emplace_back();
        w.names.push_back(name);a.center=vectorOf(j.center);
        if(j.rotation){
            const auto q=vectorOf(*j.rotation);
            ensure(std::abs(glm::length(q)-1)<.001f,"World rotation must be normalized");
            a.rotation=glm::normalize(glm::quat(q.w,q.x,q.y,q.z));
        }
        a.color=vectorOf(j.paint.rgb);a.roughness=j.paint.roughness;
        a.paint=paintId(j.paint.finish);a.visible=j.visible;
        if(j.when)switch(*j.when){
            case wire::VisibilityGate::Pad:a.gate=Instance::Pad;break;
            case wire::VisibilityGate::Dry:a.gate=Instance::Dry;break;
            case wire::VisibilityGate::Wet:a.gate=Instance::Wet;break;
        }
        shape(a,j.geometry,budget);
        ensure(j.mass.has_value()==j.grab.has_value(),"Grabbable geometry requires mass and grab together");
        if(j.mass){
            ensure(a.gate==Instance::Any&&w.physics.bodies.size()<2048,"Invalid conditional or oversized physics batch");
            ensure(a.kind==Instance::Sphere||a.kind==Instance::Box,"Collision geometry must be a sphere or box");
            if(a.kind==Instance::Sphere)ensure(a.dimensions.x==a.dimensions.y&&a.dimensions.y==a.dimensions.z,"Collider is not a sphere");
            auto& b=w.physics.bodies.emplace_back();
            b.id=uint32_t(w.instances.size());b.position=a.center;
            auto q=a.rotation;b.rotation={q.x,q.y,q.z,q.w};
            b.mass=*j.mass;b.grabbable=*j.grab;
            ensure(!b.mass||b.mass>=.001f,"Body mass is too small");
            if(!b.mass)ensure(!b.grabbable,"Cannot pick up a static collider");
            b.halfExtents=a.dimensions*.5f;b.radius=a.dimensions.x;
            b.shape=a.kind==Instance::Sphere?BodyShape::Sphere:BodyShape::Box;
            if(b.mass>0)a.object=3+dynamic++;
        }
        if(const auto& p=j.parent){
            auto id=p->id;
            ensure(!j.mass&&id<w.instances.size()&&dynamicBody(w,id,p->body),
                   "Visual part has an invalid dynamic parent");
            a.relative=true;a.object=id?w.instances[id-1].object:1;
        }
    }
}
void loadDrives(World& world,const std::vector<wire::DriveInput>& list,double duration,double physical){
    size_t total=0;
    std::vector<size_t> byId(world.names.size(),SIZE_MAX);
    for(const auto& d:list){
        const uint32_t id=d.id;
        ensure(dynamicBody(world,id,d.body),"Unknown or static drive body");
        bool animation=d.clock==wire::DriveClock::Animation;
        if(byId[id]==SIZE_MAX){
            byId[id]=world.drives.size();
            world.drives.push_back({id,animation,{}});
        }
        auto& lane=world.drives[byId[id]];
        ensure(lane.animation==animation,"Use a single clock per driven body");
        auto& window=lane.intervals.emplace_back();
        window.start=d.start;window.end=d.end;
        ensure(window.end<=(animation?duration:physical),"Invalid time on drive curve");
        ensure(window.start+1.e-6<=window.end,"Empty drive window");
        window.velocity=d.followVelocity;
        auto& drive=window.drive;drive.id=id;
        drive.frequencyHz=d.frequencyHz;drive.dampingRatio=d.dampingRatio;
        drive.maxForce=d.maxForce;drive.maxTorque=d.maxTorque;
        ensure(drive.maxForce>0||drive.maxTorque>0,"Drive needs a force or torque channel");
        total+=d.keys.size();
        ensure(total<=65536,"Invalid drive key count");
        window.keys.reserve(d.keys.size());
        for(const auto& k:d.keys){
            DriveKey key;key.t=k.t;
            ensure(key.t>=window.start&&key.t<=window.end&&(window.keys.empty()||key.t>=window.keys.back().t+1.e-6),
                   "Expected increasing drive keys within their interval");
            ensure(!drive.maxForce||k.position,"Drive force requires a position");
            ensure(!drive.maxTorque||k.rotation,"Drive torque requires a rotation");
            if(k.position)key.position=vectorOf(*k.position);
            if(k.rotation){
                auto q=vectorOf(*k.rotation);
                ensure(std::abs(glm::length(q)-1.f)<=.0011f,"Drive rotation must be normalized");
                key.rotation=glm::normalize(glm::quat(q.w,q.x,q.y,q.z));
            }
            if(k.ease==wire::DriveInterpolation::Linear)key.ease=DriveKey::Linear;
            if(k.ease==wire::DriveInterpolation::Step)key.ease=DriveKey::Step;
            if(!window.keys.empty()){
                auto& a=window.keys.back();
                if(glm::dot(a.rotation,key.rotation)<0)key.rotation=-key.rotation;
                // Shortest arc in world space. Keep its angular displacement
                // outside the fixed loop, including the q / -q double cover.
                const auto q=glm::normalize(key.rotation*glm::conjugate(a.rotation));
                glm::vec3 axis(q.x,q.y,q.z);float length=glm::length(axis);
                a.angle=length>1.e-7f?axis*(2*std::atan2(length,q.w)/length):axis*2.f;
            }
            window.keys.push_back(key);
        }
    }
    for(auto& lane:world.drives){
        std::ranges::sort(lane.intervals,{},&DriveInterval::start);
        double end=-1;
        for(auto& iv:lane.intervals){
            ensure(iv.start>=end,"Overlapping drive intervals");end=iv.end;
        }
    }
}
}
BodyDrive DriveInterval::sample(double t,float speed)const{
    auto result=drive;
    auto next=std::ranges::upper_bound(keys,t+1.e-9,{},&DriveKey::t);
    const auto& a=next==keys.begin()?*next:next[-1];
    auto q=a.rotation;result.position=a.position;
    if(next!=keys.begin()&&next!=keys.end()&&a.ease!=DriveKey::Step){
        double dt=next->t-a.t;
        float u=float(std::clamp((t-a.t)/dt,0.,1.));
        float scale=velocity?speed/float(dt):0.f;
        if(a.ease==DriveKey::Smooth){scale*=6*u*(1-u);u=u*u*(3-2*u);}
        if(result.maxForce>0){
            result.position=glm::mix(a.position,next->position,u);
            result.linearVelocity=(next->position-a.position)*scale;
        }
        if(result.maxTorque>0){
            q=glm::normalize(glm::slerp(a.rotation,next->rotation,u));
            result.angularVelocity=a.angle*scale;
        }
    }
    result.rotation={q.x,q.y,q.z,q.w};return result;
}
void DriveLane::append(double physical,double local,float speed,std::vector<BodyDrive>& dst)const{
    const double t=animation?local:physical;
    const auto next=std::ranges::upper_bound(intervals,t+1.e-9,{},&DriveInterval::start);
    if(next!=intervals.begin()&&t+1.e-9<next[-1].end)dst.push_back(next[-1].sample(t,animation?speed:1.f));
}
std::shared_ptr<const World> World::compile(std::optional<wire::WorldInput> specification,double duration,double physicalEnd){
    auto w=std::make_shared<World>();
    if(!specification){
        physical(*w,{});
        return w;
    }
    ensure(duration>=0&&duration<=3600&&physicalEnd>=0&&physicalEnd<=3600,"Invalid time on drive curve");
    auto& input=*specification;
    physical(*w,input.physics);scenery(*w,input.instances);
    const auto& c=w->physics;
    if(const auto& lights=input.lights){
        w->center=vectorOf(lights->focus);w->shadowRadius=lights->halfWidth;
        static_assert(wire::LightRig::max_points==std::tuple_size_v<decltype(w->points)>);
        for(const auto& l:lights->points){
            const auto slot=w->lights++;
            auto& lamp=w->points[slot];
            lamp.position=vec4(vectorOf(l.at),l.radius);
            lamp.energy=vec4(vectorOf(l.rgb),l.power);
            if(l.body){
                const auto& name=*l.body;
                uint32_t object=0;
                if(name=="$prop"&&c.enableProp)object=1;
                else if(name=="$hand"&&c.enableHand)object=2;
                else{
                    auto it=std::ranges::find(w->names,name);
                    ensure(it!=w->names.end()&&it!=w->names.begin(),"Unknown light body");
                    const uint32_t id=uint32_t(it-w->names.begin());
                    auto b=std::ranges::find(c.bodies,id,&SceneBody::id);
                    ensure(b!=c.bodies.end(),"Unknown light body");
                    const auto& part=w->instances[id-1];
                    if(!b->mass){
                        lamp.position=vec4(part.center+part.rotation*vec3(lamp.position),lamp.position.w);
                        continue;
                    }
                    object=part.object;
                }
                ensure(object>0&&object<=0xffffu,"Invalid light parent slot");
                w->lightParents[slot/2]|=object<<(16*(slot%2));
                // Radius is strictly positive on input. Its sign tags a
                // body-relative light. Attenuation still uses radius squared.
                lamp.position.w=-lamp.position.w;
            }
        }
    }
    if(input.drives)loadDrives(*w,*input.drives,duration,physicalEnd);
    for(const auto& entry:input.forces){
        auto& f=w->forces.emplace_back();
        f.start=float(entry.start);f.end=float(entry.end);
        ensure(f.end>f.start&&entry.end<=duration,"Invalid force interval");
        auto& b=f.command;b.id=entry.id;
        ensure(dynamicBody(*w,b.id,entry.body),"Force applied to missing or static body");
        b.force=vectorOf(entry.force);
        if(entry.torque)b.torque=vectorOf(*entry.torque);
    }
    std::ranges::stable_sort(w->forces,{},&ForceWindow::start);
    return w;
}
} // namespace studio
