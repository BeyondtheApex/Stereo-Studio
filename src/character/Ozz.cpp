#include "MotionLibrary.hpp"
#include <ozz/animation/offline/animation_builder.h>
#include <ozz/animation/offline/raw_animation.h>
#include <ozz/animation/runtime/animation.h>
#include <ozz/animation/runtime/sampling_job.h>
#include <ozz/base/maths/soa_transform.h>
#include <ozz/base/maths/simd_math.h>
#include <mutex>

namespace studio::rig {
namespace {
namespace o=ozz::animation;
namespace m=ozz::math;
namespace offline=ozz::animation::offline;

struct Converted {
    ozz::unique_ptr<o::Animation> clip;
};
std::shared_ptr<const Converted> convert(const MotionSet& source,int index) {
    auto out=std::make_shared<Converted>();
    const auto& motion=source.motions[index];
    offline::RawAnimation input;
    input.name=source.clips[index].name.c_str();
    input.duration=source.clips[index].duration;
    check(input.duration>0,"ozz needs a clip with a positive duration");
    input.tracks.resize(source.nodes.size());
    for(const auto& track:motion.tracks) {
        if(track.curve!=Curve::Linear)continue;
        auto& tr=input.tracks[track.node];
        for(size_t i=0;i<track.time.size();++i) {
            const float t=track.time[i]-motion.start;
            const auto v=track.values[i];
            check(finite(v),"invalid compressed animation channel");
            if(track.kind==Property::Rotation) {
                const auto q=glm::normalize(glm::quat(v.w,v.x,v.y,v.z));
                tr.rotations.push_back({t,m::Quaternion(q.x,q.y,q.z,q.w)});
            } else {
                const m::Float3 p{v.x,v.y,v.z};
                for(int axis=0;axis<3;++axis)
                    check(std::abs(v[axis])<=65504,"motion exceeds ozz half-float range. Use sampler 'native'.");
                if(track.kind==Property::Position)tr.translations.push_back({t,p});
                if(track.kind==Property::Scale)tr.scales.push_back({t,p});
            }
        }
    }
    check(input.Validate(),"cannot encode the motion in ozz. Use sampler 'native'.");
    out->clip=offline::AnimationBuilder{}(input);
    check(bool(out->clip),"ozz failed to build the clip");
    return out;
}

// The source track arrays and the compressed data can be shared by unrelated
// actors. Only the decompressor's cursor and output are private to a layer.
std::shared_ptr<const Converted> sharedClip(const MotionSet& src,int index) {
    static std::mutex lock;
    static std::unordered_map<const Motion*,std::weak_ptr<const Converted>> cache;
    std::lock_guard guard(lock);
    const auto key=&src.motions[index];
    if(auto found=cache.find(key);found!=cache.end())if(auto x=found->second.lock())return x;
    auto baked=convert(src,index);
    std::erase_if(cache,[](const auto& pair){return pair.second.expired();});
    cache[key]=baked;
    return baked;
}

class OzzSampler final : public ClipSampler {
    std::shared_ptr<const Converted> converted;
    mutable o::SamplingJob::Context context;
    mutable std::vector<m::SoaTransform> soa;
    mutable std::vector<Transform> values;
public:
    OzzSampler(const MotionSet& src,int index) :
        converted(sharedClip(src,index)),context(int(src.nodes.size())),
        soa(converted->clip->num_soa_tracks()),values(src.nodes.size()) {}
    size_t bytes() const override {return converted->clip->size();}
    const Transform* sample(float ratio) const override {
        o::SamplingJob job;
        job.ratio=ratio;job.context=&context;job.animation=converted->clip.get();
        job.output={soa.data(),soa.size()};
        check(job.Run(),"ozz sampling failed");
        for(size_t base=0;base<values.size();base+=4) {
            const auto& lane=soa[base/4];
            float buf[3][4][4];
            m::StorePtrU(lane.translation.x,buf[0][0]);
            m::StorePtrU(lane.translation.y,buf[0][1]);
            m::StorePtrU(lane.translation.z,buf[0][2]);
            m::StorePtrU(lane.rotation.x,buf[1][0]);
            m::StorePtrU(lane.rotation.y,buf[1][1]);
            m::StorePtrU(lane.rotation.z,buf[1][2]);
            m::StorePtrU(lane.rotation.w,buf[1][3]);
            m::StorePtrU(lane.scale.x,buf[2][0]);
            m::StorePtrU(lane.scale.y,buf[2][1]);
            m::StorePtrU(lane.scale.z,buf[2][2]);
            for(size_t j=0;j<4&&base+j<values.size();++j) {
                auto& t=values[base+j];
                t.pos={buf[0][0][j],buf[0][1][j],buf[0][2][j]};
                t.rot=glm::normalize(glm::quat(buf[1][3][j],buf[1][0][j],buf[1][1][j],buf[1][2][j]));
                t.scale={buf[2][0][j],buf[2][1][j],buf[2][2][j]};
            }
        }
        return values.data();
    }
};
} // namespace
std::unique_ptr<ClipSampler> makeOzz(const std::shared_ptr<const MotionSet>& src,int index) {
    return std::make_unique<OzzSampler>(*src,index);
}
} // namespace studio::rig
