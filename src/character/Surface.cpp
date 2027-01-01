#include "Internal.hpp"

namespace studio {
using namespace rig;

vec3 Character::surfacePoint(uint32_t index) const {
    const auto& d=data();
    const auto& mesh=*d.asset;
    vec3 p(mesh.vertices.at(index).position);
    if(!mesh.deltas.empty()){
        const auto r=mesh.morphRanges[index];
        for(auto j=r.x;j<r.x+r.y;++j){
            const auto v=mesh.deltas[j].position;
            p+=vec3(v)*d.morphWeights[size_t(v.w)];
        }
    }
    return skinMatrix(index)*vec4(p,1);
}

std::vector<glm::uvec3> Character::sectionTriangles(LimbSection part,bool left) const {
    if(part==LimbSection::Hand)return handTriangles(left);
    const auto& mesh=*data().asset;
    const auto& leg=mesh.legs[left?1:0];
    const auto& arm=mesh.arms[left?1:0];
    int root=none,exclude=none;
    switch(part){
        case LimbSection::UpperLeg:root=leg.hip;exclude=leg.knee;break;
        case LimbSection::LowerLeg:root=leg.knee;exclude=leg.ankle;break;
        case LimbSection::WholeLeg:root=leg.hip;break;
        case LimbSection::Foot:root=leg.ankle;break;
        case LimbSection::UpperArm:root=arm.upper;exclude=arm.lower;break;
        case LimbSection::Forearm:root=arm.lower;exclude=arm.hand;break;
        default:return {};
    }
    if(root==none)return {};
    // A subtree with the distal chain removed also selects twist bones.
    auto inside=[&](int parent,int node){
        return parent!=none&&mesh.nodes[parent].begin<=node&&node<mesh.nodes[parent].end;
    };
    std::vector<bool> selected;
    for(const auto& slot:mesh.slots){
        const int begin=mesh.nodes[slot.node].begin;
        selected.push_back(inside(root,begin)&&!inside(exclude,begin));
    }
    std::vector<bool> section(mesh.vertices.size());
    for(size_t i=0;i<mesh.vertices.size();++i){
        const auto& v=mesh.vertices[i];
        float w=0;
        for(int j=0;j<4;++j)if(v.joints[j]<selected.size()&&selected[v.joints[j]])w+=v.weights[j];
        section[i]=w>=.5f;
    }
    std::vector<glm::uvec3> faces;
    for(size_t i=0;i<mesh.indices.size();i+=3){
        const auto a=mesh.indices[i],b=mesh.indices[i+1],c=mesh.indices[i+2];
        if(section[a]||section[b]||section[c])faces.push_back({a,b,c});
    }
    return faces;
}
} // namespace studio
