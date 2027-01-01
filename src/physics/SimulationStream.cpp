#include "SimulationStream.hpp"
#include "../../shaders/poseLayout.slangh"
#include <cstring>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <glm/gtc/quaternion.hpp>
#include <stdexcept>
#include <utility>

namespace studio {

uint32_t PhysicsStreamLimits::slots() const {
    const uint64_t count=2u+uint64_t(singleReaders)+2ull*pairReaders+(keepPrevious||pairReaders?1u:0u);
    if(count>64)throw std::invalid_argument("Simulation read sets exceed the physics slot limit");
    return uint32_t(count);
}

bool PhysicsSample::compatible(VkDevice d,VkQueue q,uint32_t family) const noexcept {
    return device==d && queue==q && queueFamily==family;
}

bool PhysicsSample::owns(const PhysicsState& s) const noexcept {
    const auto same=[](VkDescriptorBufferInfo a,VkDescriptorBufferInfo b){
        return a.buffer==b.buffer && a.offset==b.offset && a.range==b.range;
    };
    const auto& a=state.gpu;
    const auto& b=s.gpu;
    const auto& x=state.dynamics;
    const auto& y=s.dynamics;
    return state.generation==s.generation && state.topology==s.topology && state.tick==s.tick &&
           a.buffer==b.buffer && a.slot==b.slot && a.bytes==b.bytes &&
           a.bodyCount==b.bodyCount && a.deviceSolved==b.deviceSolved &&
           same(x.pad,y.pad) && same(x.fluid,y.fluid) &&
           x.padColumns==y.padColumns && x.padRows==y.padRows && x.fluidCount==y.fluidCount;
}

std::optional<RigidState> PhysicsSample::bodyState(uint32_t id) const noexcept {
    if(id==propBody && propValid())return state.prop;
    const auto item=std::ranges::lower_bound(bodies,id,{},&SampleBody::id);
    return item==bodies.end()||item->id!=id?std::nullopt:item->state;
}

static_assert(sizeof(RigidPose)==STUDIO_POSE_STRIDE && sizeof(glm::vec4)==STUDIO_POSE_XYZ);

const std::byte* PhysicsSample::mappedPose(uint32_t id) const noexcept {
    if(transforms_.empty())return nullptr;
    const auto it=std::ranges::lower_bound(lanes_,id,{},&Lane::id);
    if(it==lanes_.end() || it->id!=id)return nullptr;
    return transforms_.data()+size_t(it->index)*STUDIO_POSE_STRIDE;
}

bool PhysicsSample::hasPose(uint32_t id) const noexcept {
    return mappedPose(id)!=nullptr || bool(bodyState(id));
}

std::optional<RigidPose> PhysicsSample::bodyPose(uint32_t id) const noexcept {
    if(const auto* src=mappedPose(id)){
        RigidPose p;
        std::memcpy(&p.rotation,src,sizeof(p.rotation));
        std::memcpy(&p.position,src+STUDIO_POSE_XYZ,sizeof(p.position));
        return p;
    }
    if(const auto s=bodyState(id))return RigidPose{s->position,s->rotation};
    return {};
}

namespace simulation_detail {

constexpr uint32_t none=UINT32_MAX;
using Status=PhysicsCommitStatus;

struct Slot {
    std::atomic<uint32_t> readers{};
    PhysicsSample sample;
    std::vector<SampleBody> bodies;
    bool cut{};
};

static void clearEdges(PhysicsState& s) {
    s.justGrabbed=s.justReleased=false;
    s.contacts.entered=s.contacts.exited=s.contacts.cancelled=false;
}

static PhysicsState summary(PhysicsState s) {
    s.gpu={};
    s.dynamics={};
    return s;
}

static bool changed(const PhysicsState& a,const PhysicsState& b) noexcept {
    const auto& l=a.contacts;
    const auto& r=b.contacts;
    if(b.justGrabbed || b.justReleased || r.entered || r.exited || r.cancelled ||
       a.grabbed!=b.grabbed || a.grabbedId!=b.grabbedId)return true;
    if(l.sampled!=r.sampled)return true;
    if(!l.sampled)return false;
    return !l.valid || !r.valid || l.handTable!=r.handTable || l.handProp!=r.handProp ||
           l.propTable!=r.propTable || l.bodyId!=r.bodyId;
}

static PhysicsBufferView copied(VkDescriptorBufferInfo b) {
    if(!b.buffer)return {};
    return {b.buffer,b.offset,b.range,VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT,dynamicsBufferUsage};
}

struct Store {
    inline static std::atomic_uint64_t worlds{};
    const uint64_t world{worlds.fetch_add(1,std::memory_order_relaxed)+1};
    PhysicsDevice device;
    PhysicsConfig config;
    const uint32_t capacity;
    const bool history;
    std::vector<PhysicsSample::Lane> lanes;
    std::unique_ptr<Slot[]> slots;
    std::unique_ptr<Physics> physics;
    std::mutex writer;
    // This lock protects indices and counters only. SDK work, device waits,
    // allocations and body queries never happen while it is held.
    mutable std::mutex index;
    PhysicsStreamStats counters;
    uint32_t current=none,previous=none,reserved=none,cursor{};
    bool prepared{},deferredCut{};

    template<class... Source>
    Store(const PhysicsDevice& d,PhysicsConfig c,PhysicsStreamLimits limits,const Source&... source)
        :device(d),config(std::move(c)),capacity(limits.slots()),
         history(limits.keepPrevious||limits.pairReaders),slots(std::make_unique<Slot[]>(capacity)) {
        config.frameSlots=capacity;
        counters.slots=capacity;
        physics=std::make_unique<Physics>(source...,config);
    }

    bool unreserved(uint32_t i) const noexcept {
        return i!=current && i!=previous && i!=reserved;
    }
    bool free(uint32_t i) const noexcept {
        // A reader obtained from latest/bracket holds index while pinning.
        // A copied lease always has an existing reader as its source.
        return unreserved(i) && slots[i].readers.load(std::memory_order_acquire)==0;
    }

    uint32_t reserve() {
        std::lock_guard guard(index);
        if(counters.failed)throw std::logic_error("Reset required after unsuccessful simulation");
        for(uint32_t n=0;n<capacity;++n) {
            const uint32_t i=(cursor+n)%capacity;
            if(free(i))return reserved=i;
        }
        ++counters.pressure;
        return none;
    }

    void checkBodies(std::span<const uint32_t> ids,const PhysicsConfig& cfg) const {
        if(ids.size()>cfg.bodies.size()+size_t(cfg.enableProp))
            throw std::invalid_argument("Requested body set exceeds the scene's identity budget");
    }

    void initialize(std::span<const uint32_t> ids) {
        // Only rebuild at a reader-free generation transition. The indices
        // come from SceneBodies, so sparse ids and static obstacles are safe.
        lanes.clear();
        lanes.reserve(config.bodies.size());
        for(const auto& body:config.bodies)
            if(const auto lane=physics->packedIndex(body.id))lanes.push_back({body.id,*lane});
        std::ranges::sort(lanes,{},&PhysicsSample::Lane::id);
        for(const auto& lane:lanes)
            if(lane.index>=lanes.size())throw std::logic_error("Invalid published body index");
        for(uint32_t i=0;i<capacity;++i)slots[i].bodies.reserve(config.bodies.size()+size_t(config.enableProp));
        commit(0,physics->state(),ids,true);
    }

    PhysicsCommit commit(uint32_t i,const PhysicsState& state,std::span<const uint32_t> ids,bool cut) {
        Slot& destination=slots[i];
        auto& s=destination.sample;
        s.buffers={};
        s.ready=physics->publicationReady();
        s.bodies={};
        s.transforms_=physics->mappedTransforms();
        if(!s.transforms_.empty() && s.transforms_.size()!=lanes.size()*STUDIO_POSE_STRIDE)
            throw std::logic_error("Mismatched published body layout");
        s.lanes_=lanes;
        s.state=state;
        clearEdges(s.state);
        s.slot=i;
        s.world=world;
        s.device=device.device;
        s.queue=device.queue;
        s.queueFamily=device.family;
        s.handEnabled=config.enableHand;
        s.propEnabled=config.enableProp;
        const auto& p=state.gpu;
        if(p.buffer) {
            if(p.slot!=i)throw std::logic_error("Solver published an unexpected pose slot");
            s.buffers[PhysicsSample::Pose]={p.buffer,0,p.bytes,
                p.deviceSolved ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_2_COPY_BIT :
                                 VK_PIPELINE_STAGE_2_HOST_BIT,
                p.deviceSolved ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT|VK_ACCESS_2_TRANSFER_WRITE_BIT :
                                 VK_ACCESS_2_HOST_WRITE_BIT,poseBufferUsage};
        }
        s.buffers[PhysicsSample::Pad]=copied(state.dynamics.pad);
        s.buffers[PhysicsSample::Fluid]=copied(state.dynamics.fluid);
        // Preserve the actual producer queue. Only coherent mapped host
        // writes may be imported on another queue without a device signal.
        if(device.consumer&&device.consumer!=device.queue&&!s.ready) {
            const bool deviceWrites=std::ranges::any_of(s.buffers,[](const PhysicsBufferView& b){
                return b.buffer && (b.stages!=VK_PIPELINE_STAGE_2_HOST_BIT || b.access!=VK_ACCESS_2_HOST_WRITE_BIT);
            });
            if(deviceWrites)throw std::logic_error("Missing completion on a cross-queue device publication");
        }
        destination.bodies.clear();
        // This slot was reserved at world initialization. Build the membership
        // index in-place before asking the SDK for each unique state once.
        for(const auto id:ids)
            if(id!=propBody || !s.propValid())destination.bodies.push_back({id,{}});
        if(destination.bodies.size()>1) {
            auto& rows=destination.bodies;
            if(!std::ranges::is_sorted(rows,{},&SampleBody::id))
                std::ranges::sort(rows,{},&SampleBody::id);
            const auto duplicates=std::ranges::unique(rows,{},&SampleBody::id);
            rows.erase(duplicates.begin(),rows.end());
        }
        for(auto& row:destination.bodies)row.state=physics->bodyState(row.id);
        s.bodies=destination.bodies;
        std::lock_guard guard(index);
        destination.cut=cut || deferredCut || current==none || changed(slots[current].sample.state,state);
        deferredCut=false;
        previous=history?current:none;
        current=i;
        cursor=(i+1u)%capacity;
        reserved=none;
        s.sequence=++counters.publications;
        counters.transitioning=counters.failed=false;
        return {Status::Published,summary(state),i,s.sequence};
    }

    void fault() {
        std::lock_guard guard(index);
        reserved=none;
        counters.transitioning=false;
        counters.failed=true;
    }

    Status transition(PhysicsConfig* next,std::span<const uint32_t> ids) {
        std::unique_lock lock(writer,std::try_to_lock);
        if(!lock)return Status::ProducerBusy;
        if(!next && !prepared)throw std::logic_error("No prepared simulation");
        checkBodies(ids,next?*next:config);
        {
            std::lock_guard guard(index);
            for(uint32_t i=0;i<capacity;++i) {
                if(slots[i].readers.load(std::memory_order_acquire)){
                    ++counters.pressure;
                    return Status::ReaderPressure;
                }
            }
            counters.transitioning=true;
            previous=current=none;
        }
        try {
            if(next){
                prepared=false;
                next->frameSlots=capacity;
                physics->reset(*next);
                config=std::move(*next);
            }else physics->rewindLoop();
            initialize(ids);
            return Status::Published;
        }catch(...){
            fault();
            throw;
        }
    }
};

} // namespace simulation_detail

using simulation_detail::Store;
using simulation_detail::Status;
using simulation_detail::none;

PhysicsRead::PhysicsRead(const std::shared_ptr<Store>& owner,uint32_t slot) noexcept
    :owner_(owner),slot_(slot) {
    if(owner_)owner_->slots[slot_].readers.fetch_add(1,std::memory_order_relaxed);
}
PhysicsRead::PhysicsRead(const PhysicsRead& other) noexcept:PhysicsRead(other.owner_,other.slot_) {}
PhysicsRead::PhysicsRead(PhysicsRead&& other) noexcept=default;
PhysicsRead& PhysicsRead::operator=(const PhysicsRead& other) noexcept {
    if(this!=&other)*this=PhysicsRead(other);
    return *this;
}
PhysicsRead& PhysicsRead::operator=(PhysicsRead&& other) noexcept {
    if(this!=&other) {
        reset();
        owner_=std::move(other.owner_);
        slot_=other.slot_;
    }
    return *this;
}
void PhysicsRead::reset() noexcept {
    if(owner_) {
        owner_->slots[slot_].readers.fetch_sub(1,std::memory_order_release);
        owner_.reset();
    }
}
PhysicsRead::~PhysicsRead(){reset();}
bool PhysicsRead::canBlendTo(const PhysicsRead& high) const noexcept {
    if(!owner_ || owner_!=high.owner_ || slot_==high.slot_)return false;
    const auto& a=owner_->slots[slot_].sample;
    const auto& b=owner_->slots[high.slot_];
    if(b.cut || b.sample.state.generation!=a.state.generation ||
       b.sample.state.topology!=a.state.topology || b.sample.state.tick<=a.state.tick ||
       b.sample.state.tick-a.state.tick!=1 || b.sample.sequence-a.sequence!=1 ||
       b.sample.handValid()!=a.handValid() || b.sample.propValid()!=a.propValid())return false;
    const auto& u=a.state.dynamics;
    const auto& v=b.sample.state.dynamics;
    if(u.padColumns!=v.padColumns || u.padRows!=v.padRows || u.fluidCount!=v.fluidCount ||
       u.fluidRadius!=v.fluidRadius || a.state.gpu.deviceSolved!=b.sample.state.gpu.deviceSolved ||
       a.state.gpu.bodyCount!=b.sample.state.gpu.bodyCount)return false;
    for(size_t i=0;i<a.buffers.size();++i) {
        auto& x=a.buffers[i];auto& y=b.sample.buffers[i];
        if(x.bytes!=y.bytes || bool(x.buffer)!=bool(y.buffer) || (x.buffer && x.buffer==y.buffer))return false;
    }
    return true;
}
const PhysicsSample* PhysicsRead::operator->() const noexcept {
    return owner_?&owner_->slots[slot_].sample:nullptr;
}

SimulationStream::SimulationStream(const PhysicsDevice& device,PhysicsConfig config,PhysicsStreamLimits limits,
                                   std::span<const uint32_t> initial)
    :owner_(std::make_shared<Store>(device,std::move(config),limits,device)) {
    owner_->checkBodies(initial,owner_->config);
    owner_->initialize(initial);
}
SimulationStream::SimulationStream(const PhysicsSdk& sdk,const PhysicsDevice& device,PhysicsConfig config,
                                   PhysicsStreamLimits limits,std::span<const uint32_t> initial)
    :owner_(std::make_shared<Store>(device,std::move(config),limits,sdk,device)) {
    owner_->checkBodies(initial,owner_->config);
    owner_->initialize(initial);
}
SimulationStream::SimulationStream(const SimulationStream& domain,PhysicsConfig config,PhysicsStreamLimits limits,
                                   std::span<const uint32_t> initial) {
    auto& source=*domain.owner_;
    std::lock_guard guard(source.writer);
    owner_=std::make_shared<Store>(source.device,std::move(config),limits,*source.physics);
    owner_->checkBodies(initial,owner_->config);
    owner_->initialize(initial);
}
SimulationStream::~SimulationStream()=default;

PhysicsRead SimulationStream::latest() const {
    std::lock_guard guard(owner_->index);
    if(owner_->current==none)return {};
    return PhysicsRead(owner_,owner_->current);
}

PhysicsStreamStats SimulationStream::stats() const {
    auto& w=*owner_;
    std::lock_guard guard(w.index);
    auto result=w.counters;
    for(uint32_t i=0;i<w.capacity;++i) {
        const auto& slot=w.slots[i];
        if(!slot.readers.load(std::memory_order_acquire)){
            result.available+=w.unreserved(i);
            continue;
        }
        // index excludes the next writer reservation even when the last
        // reader releases its lease while the sample is being counted.
        ++result.pinned;
        for(size_t j=0;j<slot.sample.buffers.size();++j){
            const auto bytes=slot.sample.buffers[j].bytes;
            result.pinnedChannels[j]+=bytes;
            result.pinnedBytes+=bytes;
        }
    }
    return result;
}

PhysicsCommit SimulationStream::step(PhysicsInput input,std::span<const uint32_t> ids,bool cut) {
    if(input.receipt)*input.receipt={};
    auto& w=*owner_;
    std::unique_lock lock(w.writer,std::try_to_lock);
    if(!lock)return {};
    w.checkBodies(ids,w.config);
    if(input.output==PhysicsOutput::AdvanceOnly && !ids.empty())
        throw std::invalid_argument("A deferred step cannot capture host bodies");
    input.frameSlot=w.reserve();
    if(input.frameSlot==none)return {Status::ReaderPressure};
    try {
        const auto tick=w.physics->state().tick;
        const auto state=w.physics->step(input);
        if(state.tick==tick || state.output==PhysicsOutput::AdvanceOnly) {
            std::lock_guard guard(w.index);
            w.reserved=none;
            if(state.tick==tick){
                ++w.counters.rejected;
                return {Status::Rejected,simulation_detail::summary(state),input.frameSlot};
            }
            w.deferredCut|=cut;
            ++w.counters.advanced;
            return {Status::Advanced,simulation_detail::summary(state),input.frameSlot};
        }
        return w.commit(input.frameSlot,state,ids,cut);
    }catch(...){
        w.fault();
        throw;
    }
}

PhysicsCommit SimulationStream::publish(std::span<const uint32_t> ids) {
    auto& w=*owner_;
    std::unique_lock lock(w.writer,std::try_to_lock);
    if(!lock)return {};
    w.checkBodies(ids,w.config);
    // The exclusive producer already owns current, failed and the entire
    // generation. Readers need the index lock to acquire a lease, so never
    // hold it while checking a potentially large request against immutable data.
    if(w.counters.failed)throw std::logic_error("Reset required after unsuccessful simulation");
    if(w.current!=none) {
        const auto& s=w.slots[w.current].sample;
        if(s.state.tick==w.physics->state().tick){
            for(uint32_t id:ids)
                if(!(id==propBody && s.propValid()) &&
                   !std::ranges::binary_search(s.bodies,id,{},&SampleBody::id))
                    throw std::invalid_argument("Body absent from immutable publication");
            {
                std::lock_guard guard(w.index);
                ++w.counters.reused;
            }
            return {Status::Reused,simulation_detail::summary(s.state),s.slot,s.sequence};
        }
    }
    const auto slot=w.reserve();
    if(slot==none)return {Status::ReaderPressure};
    try {
        return w.commit(slot,w.physics->publish(slot),ids,false);
    }catch(...){
        w.fault();
        throw;
    }
}

PhysicsCommitStatus SimulationStream::reset(PhysicsConfig config,std::span<const uint32_t> initial) {
    return owner_->transition(&config,initial);
}
PhysicsCommitStatus SimulationStream::rewindLoop(std::span<const uint32_t> initial) {
    return owner_->transition(nullptr,initial);
}
void SimulationStream::prepareLoop() {
    std::lock_guard lock(owner_->writer);
    owner_->physics->prepareLoop();
    owner_->prepared=true;
}
void SimulationStream::finishLoop() {
    std::lock_guard lock(owner_->writer);
    owner_->physics->finishLoop();
    owner_->prepared=false;
}
const Physics& SimulationStream::solver() const noexcept {return *owner_->physics;}

PhysicsBracket SimulationStream::bracket(PhysicsMoment target) const {
    using Match=PhysicsMatch;
    if(!(target.fraction>=0 && target.fraction<1))
        throw std::invalid_argument("A sample fraction must belong to [0,1)");
    auto& w=*owner_;
    std::lock_guard guard(w.index);
    if(w.current==none)return {};
    const auto& high=w.slots[w.current];
    const auto now=high.sample.state.tick;
    if(target.generation!=high.sample.state.generation)return {Match::WrongGeneration};
    if(target.tick>now || (target.tick==now && target.fraction))return {Match::NotReady};
    if(target.tick==now)return {Match::Exact,PhysicsRead(owner_,w.current)};
    if(w.previous==none)return {Match::TooOld};
    const auto& low=w.slots[w.previous].sample.state;
    if(target.tick<low.tick)return {Match::TooOld};
    if(target.tick==low.tick && !target.fraction)return {Match::Exact,PhysicsRead(owner_,w.previous)};
    if(now-low.tick!=1)return {Match::Gap};
    PhysicsRead a(owner_,w.previous),b(owner_,w.current);
    if(!a.canBlendTo(b))return {Match::Discontinuous};
    return {Match::Between,std::move(a),std::move(b),target.fraction};
}

PhysicsBracket SimulationStream::presentation(const PhysicsRead& high,double alpha) const {
    using Match=PhysicsMatch;
    if(!(alpha>=0 && alpha<1))
        throw std::invalid_argument("A presentation fraction must belong to [0,1)");
    auto& w=*owner_;
    if(!high)return {};
    if(high.owner_!=owner_)return {Match::WrongGeneration};
    std::lock_guard guard(w.index);
    if(w.current==none)return {};
    if(high.slot_!=w.current)return {Match::TooOld};
    if(w.previous==none)return {Match::NotReady};
    PhysicsRead low(owner_,w.previous);
    if(high->state.tick-low->state.tick!=1)return {Match::Gap};
    if(!low.canBlendTo(high))return {Match::Discontinuous};
    return {Match::Between,std::move(low),high,alpha};
}

namespace {
RigidPose pose(const RigidState& a) {return {a.position,a.rotation};}
RigidPose blend(RigidPose a,RigidPose b,double fraction) {
    const auto q=[](glm::vec4 v){return glm::quat(v.w,v.x,v.y,v.z);};
    const auto t=float(fraction);
    if(t==0.f)return a;
    const auto r=glm::normalize(glm::slerp(q(a.rotation),q(b.rotation),t));
    return {glm::mix(a.position,b.position,t),{r.x,r.y,r.z,r.w}};
}
}

std::optional<RigidPose> PhysicsBracket::handPose() const noexcept {
    if(!a || !a->handValid())return {};
    if(match==PhysicsMatch::Exact)return pose(a->state.hand);
    if(match!=PhysicsMatch::Between || !b || !b->handValid())return {};
    return blend(pose(a->state.hand),pose(b->state.hand),alpha);
}
std::optional<RigidPose> PhysicsBracket::bodyPose(uint32_t id) const noexcept {
    if(!a)return {};
    const auto from=a->bodyPose(id);
    if(!from)return {};
    if(match==PhysicsMatch::Exact)return from;
    if(match!=PhysicsMatch::Between || !b)return {};
    const auto to=b->bodyPose(id);
    if(!to)return {};
    return blend(*from,*to,alpha);
}

} // namespace studio
