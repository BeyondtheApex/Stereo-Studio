// Reuse exactly the same image kernels and exclusive ownership operations
// as the single-slot reference. Independent slots never wait on each other.
struct StreamTicks {
    Device& d;
    VkQueryPool pool{};
    explicit StreamTicks(Device& device):d(device){}
    StreamTicks(const StreamTicks&)=delete;
    ~StreamTicks(){if(pool)vkDestroyQueryPool(d.dev,pool,nullptr);}
    void init(uint32_t n){
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType=VK_QUERY_TYPE_TIMESTAMP;info.queryCount=n*4;
        STUDIO_VK(vkCreateQueryPool(d.dev,&info,nullptr,&pool));
        // Reset on graphics. A transfer-only family need not support reset.
        d.immediate([&](VkCommandBuffer cmd){vkCmdResetQueryPool(cmd,pool,0,n*4);});
    }
    void save(const Path& folder,uint32_t n,bool uploading){
        std::vector<uint64_t> ticks(size_t(n)*4);
        STUDIO_VK(vkGetQueryPoolResults(d.dev,pool,0,n*4,ticks.size()*8,ticks.data(),8,VK_QUERY_RESULT_64_BIT));
        std::ofstream csv(folder/"ticks.csv");
        csv<<"index,transfer_begin,transfer_end,shader_begin,shader_end\n";
        for(uint32_t i=0;i<n;++i){
            auto* t=ticks.data()+i*4;
            ensure(t[1]>=t[0]&&t[3]>=t[2]&&(uploading?t[2]>=t[1]:t[0]>=t[3]),
                   "Invalid timestamp order within the dependency chain");
            csv<<i<<','<<t[0]<<','<<t[1]<<','<<t[2]<<','<<t[3]<<'\n';
        }
        ensure(csv.good(),"Cannot save stream timestamps");
        std::cout<<"clock period="<<d.props.limits.timestampPeriod
                 <<" source="<<calibratedClockExtension(d.calibratedClock)<<'\n';
    }
};

void stream(Device& d,const Capabilities& api,uint32_t w,uint32_t h,const Path& asset,const Path& folder,
            bool uploading,std::string_view kind,uint32_t warm,uint32_t samples){
    constexpr uint32_t depth=3;
    const bool check=kind=="verify";
    const auto n=warm+samples+depth;
    ensure(!api.direct&&samples>=depth,"Expected staged streaming with at least three samples");
    StreamTicks ticks(d);
    if(kind=="ticks")ticks.init(n);
    struct Slot {
        std::unique_ptr<Probe> probe;
        Clock::time_point start{};
        uint32_t version{};
        double put{},submit{};
        bool capture{};
    };
    std::array<Slot,depth> slots;
    for(auto& slot:slots)slot.probe=std::make_unique<Probe>(d,api,w,h,asset,check||!uploading);
    struct Sample {uint32_t index;double frame,latency,put,submit,wait,get;uint64_t point;};
    std::vector<Sample> rows;
    rows.reserve(samples);
    std::unique_ptr<gpu::test::QueueGate> gate;
    if(check){
        gate=std::make_unique<gpu::test::QueueGate>(d);
        gate->hold();
    }
    auto previous=Clock::now();
    for(uint32_t i=0;i<n+depth;++i){
        auto& slot=slots[i%depth];
        auto& p=*slot.probe;
        if(i==depth&&gate){
            for(const auto& old:slots)
                ensure(old.probe->chain.wait(0)==VK_TIMEOUT,"Unfinished transfer slot reported ready");
            gate->afterSubmit();
            gate->release();
        }
        if(i>=depth){
            ensure(slot.version==i-depth&&p.chain.issued!=p.chain.retired,"Stale stream receipt");
            auto begin=Clock::now();
            STUDIO_VK(p.chain.wait(20'000'000'000ull));
            auto reached=Clock::now();
            if(slot.capture)p.readHost();
            auto end=Clock::now();
            if(check&&slot.capture)p.compare(uploading||(slot.version/depth)%2==0);
            if(slot.version>=warm&&slot.version<warm+samples)
                rows.push_back({slot.version,duration(previous,end),duration(slot.start,end),
                    slot.put,slot.submit,duration(begin,reached),duration(reached,end),p.chain.retired});
            previous=end;
        }
        if(i>=n)continue;
        ensure(p.chain.issued==p.chain.retired,"Attempt to overwrite a live stream slot");
        const bool first=i<depth,final=i+depth>=n,put=uploading||first;
        slot.version=i;
        slot.capture=!uploading||(check&&final);
        slot.start=Clock::now();
        if(put){
            p.input[0]=0x12340000u+i; // In-band generation marker, including consecutive identical images.
            p.uploadHost();
        }
        const auto filled=Clock::now();
        p.work(first,final,put,slot.capture,!uploading,uploading,ticks.pool,i*4);
        slot.put=duration(slot.start,filled);
        slot.submit=duration(filled,Clock::now());
    }
    ensure(rows.size()==samples,"Incomplete steady-state window");
    const auto bytes=slots[0].probe->bytes;
    uint64_t sent=0,received=0,issued=0,releases=0,staging=0;
    for(auto& slot:slots){
        auto& p=*slot.probe;
        ensure(p.releases==p.acquires&&p.chain.issued==p.chain.retired,"Unreleased transfer slot");
        sent+=p.sent;received+=p.received;issued+=p.chain.issued;releases+=p.releases;
        staging+=p.staging.bytes+p.download.bytes;
    }
    const auto puts=uploading?n:depth;
    const auto gets=uploading?(check?depth:0):n;
    ensure(sent==bytes*puts&&received==bytes*gets&&issued==n+(api.separate?puts+gets:0),
           "Missing stream uploads, captures or submissions");
    if(ticks.pool)ticks.save(folder,n,uploading);
    if(check){
        auto& last=*slots[(n-1)%depth].probe;
        std::ofstream pixels(folder/"pixels.bin",std::ios::binary);
        pixels.write(reinterpret_cast<const char*>(last.result.data()),bytes);
        ensure(pixels.good(),"Missing final image");
    }
    std::ofstream csv(folder/"samples.csv");
    csv<<"index,frame_ms,latency_ms,put_ms,submit_ms,wait_ms,get_ms,point\n";
    csv.precision(10);
    for(const auto& r:rows)
        csv<<r.index<<','<<r.frame<<','<<r.latency<<','<<r.put<<','<<r.submit<<','<<r.wait<<','<<r.get<<','<<r.point<<'\n';
    ensure(csv.good(),"Missing stream measurements");
    std::cout<<"stream slots="<<depth<<" bytes="<<bytes<<" submitted="<<n<<" sent="<<sent
             <<" received="<<received<<" handoffs="<<releases<<" submits="<<issued
             <<" staging="<<staging<<" delayed="<<(gate?depth:0)
             <<" owner="<<(api.separate?api.transfer:d.family)<<" graphics="<<d.family<<'\n';
}
