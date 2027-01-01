// One immutable view per source batch and frame slot. All logical
// views in the array share it. The source lane is a draw constant.
using MaterialFrames=std::array<Parameter,Frames>;
struct MaterialRange {
    uint32_t first,count;
    MaterialFrames views;
    Params params;
};
struct StageMaterials {
    using Ranges=std::vector<std::vector<MaterialRange>>;
    std::vector<MaterialFrames> images;
    Ranges ranges;

    Ranges resolve(const outputs::Plan& plan,const StageIndex& stage)const{
        std::map<std::string_view,const StagePart*,std::less<>> objects;
        for(auto& part:stage)
            ensure(objects.emplace(part.name,&part).second,"Duplicate stage material object");
        Ranges result(plan.pipelines.size());
        for(size_t i=0;i<result.size();++i){
            auto& dst=result[i];
            const auto& bindings=plan.pipelines[i].materials;
            dst.reserve(bindings.size());
            for(const auto& m:bindings){
                auto found=objects.find(m.object);
                if(found==objects.end())
                    throw std::invalid_argument("Unknown or hidden material object: "+m.object);
                const auto& part=*found->second;
                using Plane=wire::MaterialPlane;
                auto u=part.axes[m.plane==Plane::ZY?2:0];
                auto v=part.axes[m.plane==Plane::XZ?2:1];
                if(!part.count||glm::dot(vec3(u),vec3(u))==0||glm::dot(vec3(v),vec3(v))==0)
                    throw std::invalid_argument("Degenerate material projection: "+m.object);
                auto& range=dst.emplace_back(MaterialRange{part.first,part.count,images[m.source.batch]});
                range.params.base=u;
                range.params.surface=vec4(0,0,0,1)-v;
                range.params.flags.y=m.source.lane;
            }
            std::ranges::sort(dst,{},&MaterialRange::first);
        }
        return result;
    }
};
