// Test-only native clocks. All policies advance the same world, produce a
// foreground result every sample and deliver every sixth sample exactly 15
// frames later. Neither variant submits or waits once per body.
namespace cadence {
using Clock=std::chrono::steady_clock;
constexpr uint32_t period=6,delay=15,limit=(delay+period-1)/period;
static_assert(limit==3 && delay%period!=0);

struct Reader {
    uint32_t frame{};
    uint64_t world{},generation{},sequence{},tick{};
    PhysicsRead direct;
};
struct Snapshot {
    Resources memory;
    FrozenPhysics frozen;
    Snapshot(Device& d,const PhysicsSample& shape):memory(d,1),frozen(memory,shape){}
};

struct Row {
    uint32_t frame{},requested{},delivered{},pending{},slots{},pinned{},barriers{},jobs{},submissions{};
    uint64_t tick{},deliveredTick{},retained{},copies{},resident{},readback{},uploads{},cacheHits{};
    uint32_t currentY{},deliveredY{},elements{};
    uint64_t sourceBytes{},idleBytes{},allocations{};
    double wall{},physics{},declaration{},compile{},record{},submit{},wait{},retire{},gpu{};
    PhysicsStorage storage{};
    uint32_t producerSubmits{},sdkSubmits{},sdkTimed{};
    double simulate{},fetch{},sdkGpu{},sdkWait{};
    void producer(const PhysicsPublishMetrics& p,uint64_t at){
        ensure(p.tick==at && p.path==PhysicsPublishPath::DeviceOnly,"Stale producer timing");
        producerSubmits+=p.queueSubmissions;
        sdkSubmits+=p.sdkWaits;
        sdkTimed+=p.sdkTimedSubmissions;
        simulate+=p.simulateMs*1000;
        fetch+=p.fetchMs*1000;
        sdkGpu+=p.sdkGpuMs*1000;
        sdkWait+=p.sdkWaitMs*1000;
    }
    void write(std::ostream& out)const {
        out<<frame<<','<<tick<<','<<elements<<','<<sourceBytes<<','<<requested<<','<<delivered<<','<<deliveredTick<<','<<pending
           <<','<<slots<<','<<pinned<<','<<retained<<','<<copies<<','<<resident<<','<<readback
           <<','<<uploads<<','<<currentY<<','<<deliveredY<<','<<jobs<<','<<submissions<<','<<barriers<<','<<cacheHits
           <<','<<wall<<','<<physics<<','<<declaration<<','<<compile<<','<<record<<','<<submit<<','<<wait
           <<','<<retire<<','<<gpu<<','<<producerSubmits<<','<<sdkSubmits<<','<<sdkTimed
           <<','<<simulate<<','<<fetch<<','<<sdkGpu<<','<<sdkWait<<','<<idleBytes<<','<<allocations
           <<','<<storage.sdkDevice<<','<<storage.sdkMapped<<','<<storage.publishDevice<<','<<storage.publishMapped<<'\n';
    }
};

double us(Clock::time_point from,Clock::time_point to){
    return std::chrono::duration<double,std::micro>(to-from).count();
}

struct Run {
    std::vector<Row> rows;
    std::vector<std::byte> samples;
};

enum class Policy { Direct, Frozen, Reuse };
struct Options {
    bool small{},profile{},trace{};
    float spacing=.2f; // Vary only for API traces of speculative CCD thresholds.
};

Run run(Device& d,Kernels& kernels,Policy policy,uint32_t frames,uint32_t count,Options options={}){
    const auto [small,profile,trace,spacing]=options;
    const bool freeze=policy!=Policy::Direct;
    const bool reuse=policy==Policy::Reuse;
    ensure(frames>=period*limit && frames%period==0,"Incomplete cadence group");
    auto device=physicsDevice(d);
    PhysicsConfig cfg;
    cfg.enableHand=cfg.enableProp=cfg.enableTable=false;
    cfg.fixedDt=1.f/120;
    cfg.enableProfiling=profile;
    // Sparse IDs and a partial final work group. Free fall keeps the input
    // moving without impact. Speculative contact candidates can still grow.
    for(uint32_t i=0;i<count;++i)
        cfg.bodies.push_back({.id=13+37*i,.shape=BodyShape::Sphere,
            .position={-2.f+spacing*(i%17),90.f,-2.f+spacing*(i/17)},.radius=.04f,.mass=.18f});
    SimulationStream world(device,cfg,{.singleReaders=small?0u:limit});
    PhysicsInput input{.target=cfg.handStart,.output=PhysicsOutput::DeviceOnly};
    test::Timer timer(d);
    test::Frame frame(d);
    std::array<std::optional<Reader>,limit> work{};
    std::array<std::optional<Snapshot>,limit> snapshots{};
    Run report;
    const size_t sampleBytes=count*sizeof(Words);
    report.samples.resize(sampleBytes*(frames/period));
    auto& rows=report.rows;
    rows.reserve(frames+delay);
    Resources pool(d,1);
    SpherePass foreground(pool),background(pool);
    uint64_t tick{};
    uint32_t issued{},delivered{};
    const auto radius=cfg.bodies.front().radius;
    for(uint32_t i=0;i<frames+delay;++i) {
        auto& row=rows.emplace_back();
        row.frame=i;
        auto begin=Clock::now();
        const uint64_t target=uint64_t(i+1)*120/90;
        while(tick<target) {
            if(trace) {
                // Same queue marker as tests/physics/replay.cpp, only when
                // requested for the diagnostic API dump.
                VkQueue marker{};
                vkGetDeviceQueue(d.dev,d.family,0,&marker);
            }
            const auto step=world.step(input);
            if(step.status==Commit::ReaderPressure){
                ensure(small && !freeze && issued==1 && !delivered && world.stats().pinned==1 &&
                       world.latest()->state.tick==tick,"Unexpected backpressure or lost input");
                // No fabricated delivery. Cancel the pending reader, then
                // retry exactly the deferred step once with unchanged input.
                work[0].reset();
                const auto retry=world.step(input);
                ensure(retry.status==Commit::Published && retry.state.tick==tick+1 && !world.stats().pinned,
                       "Backpressure recovery duplicated or lost a fixed step");
                return {};
            }
            ensure(step.status==Commit::Published && step.state.tick==tick+1,"Failed fixed step");
            ++tick;
            if(profile)row.producer(world.solver().lastPublish(),tick);
        }
        auto current=world.latest();
        if(profile)row.storage=world.solver().storage().value();
        row.tick=tick;
        const auto solved=Clock::now();
        const bool request=i<frames && i%period==0;
        const bool due=i>=delay && (i-delay)%period==0 && i-delay<frames;
        auto& g=frame.graph;
        g.reset();
        const auto oldHits=g.stats().cacheHits;
        const auto before=pool.stats();
        const auto submits=frame.submissions;
        pool.begin(g,0);
        PhysicsRead none;
        PhysicsImports high(g,current),low(g,none);
        const PhysicsBindings source{high,{},low,uint64_t(i)+1};
        const auto now=source.get(PhysicsSource::Current,Channel::Pose).value();
        ensure(now.elementCount==count && now.tick==tick,"Wrong foreground publication");
        row.elements=now.elementCount;
        row.sourceBytes=now.bufferBytes;
        Reader* job=nullptr;
        Snapshot* copy=nullptr;
        if(request) {
            auto& slot=work[issued%limit];
            ensure(!slot,"Slow work exceeded its declared capacity");
            job=&slot.emplace();
            job->frame=i;
            job->world=now.world;
            job->generation=now.generation;
            job->sequence=now.sequence;
            job->tick=now.tick;
            if(freeze) {
                auto& snapshot=snapshots[issued%limit];
                if(!snapshot)snapshot.emplace(d,*current);
                copy=&*snapshot;
            }else job->direct=current;
            ++issued;
            row.requested=1;
        } else if(due) {
            job=&work[delivered%limit].value();
            ensure(i-job->frame==delay && tick-job->tick==delay*120/90,
                   "Lost or displaced slow work");
            if(freeze)copy=&snapshots[delivered%limit].value();
            row.delivered=1;
            row.deliveredTick=job->tick;
        }
        uint64_t allocationStart{},copyStart{};
        if(copy) {
            copy->memory.begin(g,0);
            allocationStart=copy->memory.stats().allocations;
            copyStart=copy->memory.stats().copiedBytes;
        }
        timer.stamp(g,false);
        foreground.add(kernels,pool,g,now,Channel::Pose,radius,request?Inspect::Positions:Inspect::None);
        if(request && copy)copy->frozen.capture(source,PhysicsSource::Current);
        if(due) {
            PhysicsImports past(g,job->direct);
            const PhysicsBindings held{past,{},low,uint64_t(job->frame)+1};
            const auto view=(copy?copy->frozen.get(Channel::Pose):
                                   held.get(PhysicsSource::Current,Channel::Pose)).value();
            ensure(view.world==job->world && view.generation==job->generation && view.tick==job->tick &&
                   view.sequence==job->sequence && view.displayVersion==uint64_t(job->frame)+1,
                   "Wrong delayed publication identity");
            background.add(kernels,pool,g,view,Channel::Pose,radius,Inspect::Positions);
        }
        timer.stamp(g,true);
        auto declared=Clock::now();
        g.compile();
        auto compiled=Clock::now();
        frame.record();
        auto recorded=Clock::now();
        frame.submitRecorded(pool);
        if(copy)copy->memory.submitted(frame.point);
        auto submitted=Clock::now();
        frame.finish(pool,0);
        if(copy){
            ensure(copy->memory.retire(0),"Capture did not share the frame completion point");
            row.copies=copy->memory.stats().copiedBytes-copyStart;
            row.allocations=copy->memory.stats().allocations-allocationStart;
        }
        auto ready=Clock::now();
        // Byte comparisons are only for validation after the terminal fence.
        // No count or dispatch decision is derived from these results.
        if(request) {
            auto actual=pool.read(foreground.spheres);
            ensure(actual.size()==sampleBytes,"Incorrect reference extent");
            std::memcpy(report.samples.data()+sampleBytes*(i/period),actual.data(),actual.size());
            row.currentY=word(actual,4);
        }
        if(due) {
            auto actual=pool.read(background.spheres);
            ensure(actual.size()==sampleBytes &&
                   !std::memcmp(report.samples.data()+sampleBytes*delivered,actual.data(),actual.size()),
                   "Delayed positions differ from the requested foreground sample");
            row.deliveredY=word(actual,4);
            if(copy){
                if(reuse)copy->frozen.recycle();
                else snapshots[delivered%limit].reset();
            }
            work[delivered%limit].reset();
            ++delivered;
        }
        current.reset();
        row.pending=issued-delivered;
        const auto status=world.stats();
        row.slots=status.slots;
        row.pinned=status.pinned;
        row.retained=status.pinnedBytes;
        for(unsigned n=0;n<limit;++n)if(snapshots[n]){
            const auto bytes=snapshots[n]->memory.stats().allocatedBytes;
            row.resident+=bytes;
            if(!work[n])row.idleBytes+=bytes;
        }
        row.readback=pool.stats().readbackBytes-before.readbackBytes;
        row.uploads=pool.stats().uploadBytes-before.uploadBytes;
        row.submissions=frame.submissions-submits;
        row.cacheHits=g.stats().cacheHits-oldHits;
        row.jobs=uint32_t(g.tasks().size());
        row.barriers=g.stats().bufferBarriers;
        row.gpu=timer.readUs();
        const auto end=Clock::now();
        row.wall=us(begin,end);
        row.physics=us(begin,solved);
        row.declaration=us(solved,declared);
        row.compile=us(declared,compiled);
        row.record=us(compiled,recorded);
        row.submit=us(recorded,submitted);
        row.wait=us(submitted,ready);
        row.retire=us(ready,end);
        ensure(!status.pressure && !status.rejected && row.pending<=limit &&
               row.pinned==(freeze?0:row.pending) && row.retained==row.pinned*now.bufferBytes &&
               row.copies==(freeze && request?now.bufferBytes:0) &&
               row.resident==(freeze?(reuse?std::min(issued,limit):row.pending)*now.bufferBytes:0) &&
               row.resident-row.idleBytes==(freeze?row.pending*now.bufferBytes:0) &&
               row.allocations==uint64_t(freeze && request && (!reuse || issued<=limit)) &&
               row.readback==(request||due?sampleBytes:0) && !row.uploads &&
               !pool.stats().copiedBytes && row.submissions==1,"Broken delivery or resource accounting");
    }
    ensure(!(small && !freeze) && issued==frames/period && delivered==issued &&
           !world.stats().pinnedBytes && !world.solver().metrics().errors,"Pending slow work at shutdown");
    return report;
}

void check(Device& d) {
    Kernels kernels(d);
    const auto direct=run(d,kernels,Policy::Direct,36,129);
    const auto frozen=run(d,kernels,Policy::Frozen,36,129);
    const auto reused=run(d,kernels,Policy::Reuse,36,129);
    ensure(direct.samples==frozen.samples && direct.samples==reused.samples,"Different foreground sphere output");
    ensure(reused.rows.size()==direct.rows.size() && reused.rows.back().idleBytes==reused.rows.back().resident &&
           reused.rows.back().idleBytes==limit*reused.rows.back().sourceBytes,"Unretired reusable storage");
    const auto& reference=direct.rows;
    const auto& trial=frozen.rows;
    ensure(reference.size()==trial.size() && reference.size()==36+delay,"Mismatched cadence duration");
    for(size_t i=0;i<trial.size();++i) {
        const auto& a=reference[i];
        const auto& b=trial[i];
        ensure(a.tick==b.tick && a.requested==b.requested && a.delivered==b.delivered &&
               a.deliveredTick==b.deliveredTick && a.pending==b.pending &&
               a.currentY==b.currentY && a.deliveredY==b.deliveredY,"Different cadence input or output");
    }
    ensure(run(d,kernels,Policy::Direct,36,129,{.small=true}).rows.empty(),"Reader pressure was not observed");
    ensure(run(d,kernels,Policy::Frozen,36,129,{.small=true}).rows.size()==trial.size(),"Frozen work starved a small pool");
    ensure(run(d,kernels,Policy::Reuse,36,129,{.small=true}).rows.size()==trial.size(),"Reuse starved a small pool");
    std::cout<<"cadence hz=120/90/15 requests=6 delivered=6 delay="<<delay<<" readers="<<limit
             <<" direct_peak="<<reference[12].retained<<" frozen_peak="<<trial[12].retained
             <<" small_direct_retry=1 small_frozen_delivered=6 small_reused_delivered=6 reused_allocations=3\n";
}

void measure(Device& d,Policy policy,uint32_t count,const char* path,Options options) {
    Kernels kernels(d);
    if(options.trace)std::cout<<"trace_spacing="<<options.spacing<<'\n';
    const auto report=run(d,kernels,policy,300,count,options);
    std::ofstream stream(path);
    ensure(stream.good(),"Cannot write cadence data");
    stream.precision(12);
    stream<<"frame,tick,elements,source_bytes,requested,delivered,delivered_tick,pending,slots,pinned,retained_bytes,copy_bytes,"
            "resident_bytes,validation_bytes,upload_bytes,current_y_bits,delivered_y_bits,tasks,submits,"
            "barriers,cache_hits,wall_us,physics_us,plan_us,compile_us,record_us,submit_us,wait_us,retire_us,gpu_us,"
            "px_submits,sdk_submits,sdk_timed,simulate_us,fetch_us,sdk_gpu_us,sdk_wait_us,idle_bytes,allocations,"
            "sdk_device_bytes,sdk_mapped_bytes,publish_device_bytes,publish_mapped_bytes\n";
    for(const auto& row:report.rows)row.write(stream);
    stream.close();
    std::ofstream samples(std::string(path)+".bin",std::ios::binary);
    samples.write(reinterpret_cast<const char*>(report.samples.data()),std::streamsize(report.samples.size()));
    samples.close();
    ensure(stream.good() && samples.good(),"Cadence write failed");
}
} // namespace cadence
