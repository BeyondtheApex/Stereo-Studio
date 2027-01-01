#include "gpu/compute/Draw.hpp"
#include "../TestFrame.hpp"
#include "../StereoTriangle.hpp"
#include "Timer.hpp"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <iostream>
#include <vector>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::test;
using namespace studio::gpu::compute;
using U=std::uint32_t;
using Clock=std::chrono::steady_clock;
constexpr U code[]{
#include "test_compute_generateBatch.inc"
};
constexpr std::array access{Use::StorageWrite,Use::StorageWrite,Use::StorageWrite};
constexpr auto storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
constexpr auto indirect=VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
constexpr auto from=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
constexpr auto to=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr VkExtent2D size{64,64};
constexpr VkFormat format=VK_FORMAT_R8G8B8A8_UNORM;
constexpr U pixels=size.width*size.height;
enum class Mode:U { Direct,Fixed,Counted };
constexpr Mode modes[]{Mode::Direct,Mode::Fixed,Mode::Counted};
constexpr const char* names[]{"direct","fixed","counted"};
struct Request {
    U count{},faultAt=UINT32_MAX,fault{},base=13;
    bool clearTail{};
};
struct Metrics {
    double gpu{},prepare{},submit{},wait{};
    U tasks{},barriers{};
};
double micros(Clock::time_point a,Clock::time_point b){return std::chrono::duration<double,std::micro>(b-a).count();}
struct Inputs {
    std::array<Binding,3> write;
    std::array<Binding,5> bindings;
    Binding target;
};

struct Fixture {
    StereoTriangle& graphics;
    Pipeline& producer;
    U maximum;
    bool indexed,countPrefix;
    DrawFeatures features;
    Resources pool;
    U commands,indices,count,checked,checkedCount,image;
    Timer timer;
    std::optional<Dispatch> writer;
    std::optional<DrawGuard> fixed,counted;
    Frame frame;
    Request payload;
    std::vector<VkDrawIndexedIndirectCommand> reference;
    std::vector<U> expected;
    std::vector<std::byte> rendered;
    U active{},overflow{},frames{},statusWords{};

    Fixture(StereoTriangle& gfx,Pipeline& kernel,const DrawValidator& validator,
            DrawFeatures profile,U n,bool withIndices,bool shareSource=false):
        graphics(gfx),producer(kernel),maximum(n),indexed(withIndices),countPrefix(shareSource),features(profile),
        pool(gfx.vk,1),commands(pool.buffer(4+32*n,storage|to)),
        indices(pool.buffer(4+24*n,storage|VK_BUFFER_USAGE_INDEX_BUFFER_BIT|to|from)),
        count(pool.buffer(8,storage)),checked(pool.buffer(24*n,storage|indirect|from)),
        checkedCount(pool.buffer(8,storage|indirect|from)),
        image(pool.image(size,format,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|from,2)),
        timer(gfx.vk),frame(gfx.vk){
        ensure(n<=pixels&&gfx.vk.maxMultiviewInstanceIndex>=1,"insufficient instance slots");
        auto f=begin();
        auto& b=f.bindings;
        auto& g=frame.graph;
        const DrawLimits limits{6*n,2};
        std::optional<Binding> view;
        if(indexed)view=b[2];
        fixed.emplace(validator,g,b[0],b[1],limits,view,DrawBatch{n,32});
        if(features.drawIndirectCount){
            counted.emplace(validator,g,b[0],b[1],limits,view,DrawBatch{n,32,b[2+indexed],b[3+indexed]});
        }
        pool.cancel();
    }
    Inputs begin(){
        auto& g=frame.graph;
        g.reset();
        pool.begin(g,0);
        auto raw=pool.bind(commands),idx=pool.bind(indices),source=pool.bind(count);
        auto safe=pool.bind(checked),total=pool.bind(checkedCount);
        Inputs f;
        f.write={Binding{raw,Use::StorageWrite},Binding{idx,Use::StorageWrite},Binding{source,Use::StorageWrite}};
        auto& b=f.bindings;
        b[0]={raw,Use::Indirect,4,(maximum-1)*32+(indexed?20u:16u)};
        b[1]={safe,Use::StorageWrite};
        if(indexed)b[2]={idx,Use::Index,4,maximum*24};
        b[2+indexed]={countPrefix?raw:source,Use::Indirect,countPrefix?0u:4u,4};
        b[3+indexed]={total,Use::StorageWrite};
        f.target={pool.bind(image),Use::Color};
        return f;
    }
    void configure(Request r,Mode mode){
        payload=r;
        active=mode==Mode::Counted||r.clearTail?r.count:maximum;
        overflow=active>maximum;
        if(overflow)active=0;
        const U instanceMask=U(features.drawIndirectFirstInstance);
        const std::array words{maximum,r.count,U(indexed),instanceMask,r.faultAt,r.fault,r.base,U(r.clearTail)};
        auto f=begin();
        writer.emplace(producer,frame.graph,f.write,words,producer.groupsForElements(maximum));
        pool.cancel();
        // These are predictions from the test input, never GPU results.
        reference.assign(maximum,{});
        expected.assign(maximum,0);
        for(U i=0;i<active;++i){
            U fault=i==r.faultAt?r.fault:0;
            if(fault==3||fault==4)expected[i]=2;
            else if(fault&&fault!=6)expected[i]=1;
            else if(indexed&&!features.fullDrawIndexUint32&&r.base>=0x01000000u)expected[i]=2;
            else if(!fault)reference[i]={6,1,6*i,std::bit_cast<std::int32_t>(0u-r.base),i&instanceMask};
        }
    }
    Metrics run(Mode mode,bool verify){
        bool direct=mode==Mode::Direct,dynamic=mode==Mode::Counted;
        auto start=Clock::now();
        auto f=begin();
        auto& g=frame.graph;
        timer.stamp(g,false);
        writer->add(g,"GPU draw arguments and count",f.write);
        std::array<Binding,4> uses{f.target};
        size_t n=1;
        DrawCommand draw;
        BufferView view{};
        if(!direct){
            auto& guard=dynamic?counted:fixed;
            draw=guard->add(g,std::span(f.bindings).first(2+indexed+2*dynamic));
            draw.reads([&](Binding field){uses.at(n++)=field;});
            if(verify){
                ensure(n==2u+indexed+dynamic&&draw.count.has_value()==dynamic&&
                       draw.countStatus.has_value()==dynamic,"incomplete graphics read set");
                ensure(draw.arguments.bytes==(maximum-1)*24+(indexed?20:16),"incorrect command span");
                if(dynamic)ensure(g.resolve(*draw.count).handle==g.resolve(f.bindings[3+indexed]).handle&&
                                  draw.count->use==Use::Indirect&&draw.count->bytes==4,"wrong count binding");
            }
        }else if(indexed){
            uses[n++]=f.bindings[2];
            view=g.resolve(f.bindings[2]);
        }
        auto target=pool.view(f.target,VK_IMAGE_VIEW_TYPE_2D_ARRAY);
        g.task(names[U(mode)],Kind::Graphics,std::span(uses).first(n),
               [this,direct,draw,target,view](VkCommandBuffer cmd){
            graphics.record(cmd,target,size,[&](VkCommandBuffer c){
                if(!direct){draw.record(c);return;}
                if(indexed)vkCmdBindIndexBuffer(c,view.handle,view.offset,VK_INDEX_TYPE_UINT32);
                for(U i=0;i<active;++i){
                    const auto& r=reference[i];
                    if(!r.indexCount)continue;
                    if(indexed)vkCmdDrawIndexed(c,r.indexCount,1,r.firstIndex,r.vertexOffset,r.firstInstance);
                    else vkCmdDraw(c,r.indexCount,1,r.firstIndex,r.firstInstance);
                }
            });
        });
        timer.stamp(g,true);
        ReadTicket picture{};
        std::vector<std::pair<ReadTicket,U>> flags;
        if(verify){
            picture=pool.readImage({f.target.resource});
            auto read=[&](Binding b,U value){
                ensure(b.bytes==4&&b.use==Use::StorageRead,"unexpected diagnostic range");
                flags.emplace_back(pool.readback(b.resource,b.bytes,b.offset),value);
            };
            if(!direct){
                rejects([&]{draw.statusFor(maximum);},"accepted out-of-bounds status");
                for(U i=0;i<maximum;++i){
                    if(maximum>65&&i!=0&&i!=maximum/2&&i+1!=maximum)continue;
                    auto status=draw.statusFor(i);
                    ensure(status.offset==24*i+20,"incorrect per-command diagnostic offset");
                    read(status,expected[i]);
                }
                if(dynamic)read(*draw.countStatus,overflow);
            }
        }
        auto prepared=Clock::now();
        frame.submit(pool);
        auto submitted=Clock::now();
        frame.finish(pool,0);
        auto ready=Clock::now();
        ++frames;
        if(verify){
            for(auto& [ticket,want]:flags){
                auto data=pool.read(ticket);
                U value{};
                ensure(data.size()==4,"diagnostic size changed");
                std::memcpy(&value,data.data(),4);
                if(value!=want)throw std::runtime_error("bad status on frame "+std::to_string(frames)+
                                    ", got "+std::to_string(value)+", expected "+std::to_string(want));
                ++statusWords;
            }
            auto bytes=pool.read(picture);
            ensure(bytes.size()==pixels*2*4,"stereo pixel count");
            if(direct)rendered.assign(bytes.begin(),bytes.end());
            else ensure(std::ranges::equal(bytes,rendered),"indirect batch changed stereo pixels");
            for(U i=0;i<pixels*2;++i){
                U slot=i%pixels;
                bool visible=slot<active&&reference[slot].indexCount;
                const U value=(visible?(i<pixels?0xff0000ffu:0xff00ff00u):0u)|
                              (visible&&reference[slot].firstInstance?0x00ff0000u:0u);
                U actual{};
                std::memcpy(&actual,bytes.data()+4*i,4);
                if(actual!=value)throw std::runtime_error("CPU pixel mismatch at "+std::to_string(i)+
                    " on frame "+std::to_string(frames));
            }
        }
        return {timer.readUs(),micros(start,prepared),micros(prepared,submitted),micros(submitted,ready),
                g.stats().tasks,g.stats().bufferBarriers};
    }
    void compare(Mode mode,Request r){
        configure(r,mode);
        run(Mode::Direct,true);
        run(mode,true);
    }
};
void retained(Fixture& f){
    auto& pool=f.pool;
    const auto sizeBytes=24*f.maximum;
    const auto commands=pool.buffer(sizeBytes,indirect|to,Owner::Static);
    const auto indices=pool.buffer(sizeBytes,VK_BUFFER_USAGE_INDEX_BUFFER_BIT|to,Owner::Static);
    const auto count=pool.buffer(4,indirect|to,Owner::Static);
    auto fields=f.begin();
    auto& g=f.frame.graph;
    auto& guard=f.counted?f.counted:f.fixed;
    auto draw=guard->add(g,std::span(fields.bindings).first(2+f.indexed+2*bool(f.counted)));
    DrawCopies copies(g);
    rejects([&]{copies.retain(draw);},"retained a live command without a snapshot");
    auto whole=draw.arguments;
    whole.bytes=sizeBytes;
    const auto target=pool.bind(commands);
    rejects([&]{copies.copy(pool,whole,whole.resource);},"accepted aliased snapshot");
    rejects([&]{copies.copy(pool,draw.arguments,target);},"accepted truncated snapshot source");
    copies.copy(pool,whole,target);
    rejects([&]{copies.copy(pool,whole,target);},"reused a snapshot destination");
    if(f.indexed){
        rejects([&]{copies.retain(draw);},"missing indices accepted");
        copies.copy(pool,*draw.indices,pool.bind(indices));
        auto outside=*draw.indices;
        outside.offset=0;
        rejects([&]{copies.resolve(outside);},"retained bytes before the index window");
        auto tail=*draw.indices;
        tail.offset+=4;tail.bytes-=4;
        ensure(copies.resolve(tail).offset==4,"incorrect relative index offset");
        auto changed=draw;changed.indices=tail;
        rejects([&]{copies.retain(changed);},"accepted shortened checked indices");
    }
    if(f.counted){
        rejects([&]{copies.retain(draw);},"missing retained count accepted");
        copies.copy(pool,*draw.count,pool.bind(count));
        auto changed=draw;changed.count->offset=4;
        rejects([&]{copies.retain(changed);},"accepted count status as the draw count");
    }
    ensure(bool(copies.retain(draw)),"incomplete draw snapshot");
    auto changed=draw;
    changed.arguments.resource=target;
    rejects([&]{copies.retain(changed);},"accepted swapped command buffer");
    changed=draw;changed.arguments.bytes-=4;
    rejects([&]{copies.retain(changed);},"accepted shortened checked commands");
    changed=draw;changed.arguments.use=Use::StorageRead;
    rejects([&]{copies.retain(changed);},"accepted a changed draw input usage");
    changed=draw;
    if(draw.indices)changed.indices.reset();
    else changed.indices=whole;
    rejects([&]{copies.retain(changed);},"accepted changed draw shape");
    pool.cancel();
    fields=f.begin();
    rejects([&]{copies.retain(draw);},"accepted a stale graph generation");
    // A slot may have the same physical handles on the next recording.
    // Even substituting every resource ID must not validate the old proof.
    DrawCopies next(g);
    draw.arguments.resource=fields.bindings[1].resource;
    whole.resource=draw.arguments.resource;
    next.copy(pool,whole,pool.bind(commands));
    if(draw.indices){
        draw.indices->resource=fields.bindings[2].resource;
        next.copy(pool,*draw.indices,pool.bind(indices));
    }
    if(draw.count){
        draw.count->resource=fields.bindings[3+f.indexed].resource;
        next.copy(pool,*draw.count,pool.bind(count));
    }
    rejects([&]{next.retain(draw);},"forged checked draw after a slot was reused");
    pool.cancel();
}
void admission(Fixture& f,const DrawValidator& validator,Device& vk){
    auto initial=f.begin();
    auto& b=initial.bindings;
    auto& g=f.frame.graph;
    DrawLimits bounds{6*f.maximum,2};
    DrawBatch batch{f.maximum,32};
    auto invalid=[&](const DrawValidator& profile,Binding raw,Binding safe,DrawBatch test,const char* reason){
        rejects([&]{DrawGuard x(profile,g,raw,safe,bounds,{},test);},reason);
    };
    auto unsupported=[&](const DrawValidator& profile,DrawBatch test,std::string_view message){
        try{DrawGuard x(profile,g,b[0],b[1],bounds,{},test);}
        catch(const std::invalid_argument& e){
            ensure(std::string_view(e.what()).find(message)!=std::string_view::npos,"wrong capability diagnostic");
            return;
        }
        throw std::runtime_error("accepted unsupported draw feature");
    };
    DrawValidator disabled(vk.dev,vk.props.limits);
    if(vk.props.limits.maxDrawIndirectCount>=2)unsupported(disabled,{2,32},"multiDrawIndirect");
    unsupported(disabled,{1,32,b[2],b[3]},"drawIndirectCount");
    auto limited=vk.props.limits;
    limited.maxDrawIndirectCount=1;
    DrawValidator cap(vk.dev,limited,vk.drawFeatures);
    unsupported(cap,{2,32},"maximum draw count");
    invalid(validator,b[0],b[1],{0,32},"zero maximum accepted");
    invalid(validator,b[0],b[1],{f.maximum,14},"undersized stride accepted");
    invalid(validator,b[0],b[1],{f.maximum,30},"misaligned stride accepted");
    if(f.maximum>1){
        invalid(validator,b[0],b[1],{f.maximum,0},"missing stride accepted");
        invalid(validator,b[0],b[1],{f.maximum,0xfffffffcu},"wrapping stride accepted");
    }
    auto shortRaw=b[0];shortRaw.bytes-=4;
    invalid(validator,shortRaw,b[1],batch,"truncated source accepted");
    auto shifted=b[0];shifted.offset=2;
    invalid(validator,shifted,b[1],batch,"misaligned source accepted");
    auto shortDst=b[1];shortDst.bytes=24*f.maximum-4;
    invalid(validator,b[0],shortDst,batch,"truncated output accepted");
    Binding aliased{b[1].resource,Use::Indirect,0,24*(f.maximum-1)+16};
    invalid(validator,aliased,b[1],{f.maximum,24},"aliased draw result accepted");
    auto stale=b;
    stale[0].offset=0;
    rejects([&]{f.fixed->add(g,std::span(stale).first(2));},"changed physical command range accepted");
    if(f.counted){
        invalid(validator,b[0],b[1],{f.maximum,32,b[2]},"missing count output accepted");
        invalid(validator,b[0],b[1],{f.maximum,32,{},b[3]},"missing count input accepted");
        auto bad=b[2];bad.offset=2;
        invalid(validator,b[0],b[1],{f.maximum,32,bad,b[3]},"misaligned count accepted");
        bad=b[2];bad.bytes=2;
        invalid(validator,b[0],b[1],{f.maximum,32,bad,b[3]},"partial count accepted");
        bad=b[3];bad.bytes=4;
        invalid(validator,b[0],b[1],{f.maximum,32,b[2],bad},"missing count status accepted");
        bad=b[2];bad.resource=b[3].resource;
        invalid(validator,b[0],b[1],{f.maximum,32,bad,b[3]},"aliased checked count accepted");
        bad=b[2];bad.resource=b[1].resource;
        invalid(validator,b[0],b[1],{f.maximum,32,bad,b[3]},"raw count aliases checked commands");
        rejects([&]{f.counted->add(g,std::span(b).first(3));},"incomplete count rebind accepted");
        stale=b;stale[2].offset=0;
        rejects([&]{f.counted->add(g,std::span(stale).first(4));},"changed physical count range accepted");
        f.pool.fill(b[0].resource);
        f.counted->add(g,std::span(b).first(4));
        rejects([&]{g.compile();},"accepted uninitialized draw count");
    }
    f.pool.cancel();
}

void timing(Fixture& f,U active){
    Request r{active};
    r.clearTail=true;
    U cases=f.counted?3:2;
    f.configure(r,Mode::Fixed);
    for(U i=0;i<cases;++i)f.run(modes[i],true);
    auto start=f.pool.stats();
    std::array<std::vector<Metrics>,3> samples;
    for(U repeat=0;repeat<39;++repeat)for(U pass=0;pass<cases;++pass){
        U id=(repeat+pass)%cases;
        auto sample=f.run(modes[id],false);
        if(repeat>=6)samples[id].push_back(sample);
    }
    auto end=f.pool.stats();
    ensure(start.readbackBytes==end.readbackBytes&&start.uploadBytes==end.uploadBytes&&
           start.allocations==end.allocations,"timed batch used staging or new allocations");
    for(U id=0;id<cases;++id){
        auto& data=samples[id];
        auto median=[&](auto member){
            std::ranges::sort(data,{},member);
            return data[data.size()/2].*member;
        };
        std::cout<<names[id]<<" indexed="<<f.indexed<<" capacity="<<f.maximum<<" active="<<active
                 <<" samples="<<data.size()<<" gpu_us="<<median(&Metrics::gpu)
                 <<" prepare_us="<<median(&Metrics::prepare)<<" record_submit_us="<<median(&Metrics::submit)
                 <<" wait_us="<<median(&Metrics::wait)<<" tasks="<<median(&Metrics::tasks)
                 <<" barriers="<<median(&Metrics::barriers)<<" allocated="<<end.allocatedBytes
                 <<" cache_hits="<<f.frame.graph.stats().cacheHits<<'\n';
    }
    for(U i=0;i<cases;++i)f.run(modes[i],true);
}
void run(Device& vk,bool measure){
    auto profile=vk.drawFeatures;
    auto limits=vk.props.limits;
    std::cout<<"features multi="<<profile.multiDrawIndirect<<" count="<<profile.drawIndirectCount
             <<" first="<<profile.drawIndirectFirstInstance<<" full_indices="<<profile.fullDrawIndexUint32
             <<" max_draws="<<limits.maxDrawIndirectCount<<" max_index="<<limits.maxDrawIndexedIndexValue
             <<" max_multiview_instance="<<vk.maxMultiviewInstanceIndex<<'\n';
    StereoTriangle graphics(vk);
    graphics.create(format,"batch.Vertex.spv","batch.Fragment.spv");
    Pipeline writer(vk.dev,limits,Module{code,"generateBatch",{64,1,1},access,32});
    DrawValidator validator(vk.dev,limits,profile);
    auto n=profile.multiDrawIndirect?std::min(65u,limits.maxDrawIndirectCount):1u;
    auto restricted=profile;
    restricted.drawIndirectFirstInstance=restricted.fullDrawIndexUint32=false;
    auto small=limits;
    small.maxComputeWorkGroupCount[0]=1;
    small.maxComputeWorkGroupCount[1]=2;
    DrawValidator narrow(vk.dev,small,restricted);
    U frames=0,statusWords=0;
    for(bool indexed:{false,true}){
        Fixture f(graphics,writer,validator,profile,n,indexed);
        if(!indexed)admission(f,validator,vk);
        retained(f);
        U middle=n/2;
        for(auto mode:{Mode::Fixed,Mode::Counted}){
            if(mode==Mode::Counted&&!f.counted)continue;
            f.compare(mode,{n});
            for(U fault:{1u,2u,5u,6u,8u})f.compare(mode,{n,middle,fault});
            if(indexed){
                f.compare(mode,{n,middle,3});
                f.compare(mode,{n,middle,4});
                if(profile.fullDrawIndexUint32&&limits.maxDrawIndexedIndexValue>=0x80000000u+6*n)
                    f.compare(mode,{n,UINT32_MAX,0,0x80000000u});
            }
            if(mode==Mode::Counted){
                f.compare(mode,{n+1,middle,1});
                f.compare(mode,{UINT32_MAX,middle,3});
                f.compare(mode,{0,middle,1});
                f.compare(mode,{1});
                f.compare(mode,{middle,middle,1});
                f.compare(mode,{n});
            }
        }
        Fixture reduced(graphics,writer,narrow,restricted,n,indexed,true);
        reduced.compare(Mode::Fixed,{n,n-1,7});
        if(indexed){
            reduced.compare(Mode::Fixed,{n,n-1,3});
            reduced.compare(Mode::Fixed,{n,UINT32_MAX,0,0x01000000u});
        }
        if(reduced.counted){
            reduced.compare(Mode::Counted,{n,n-1,7});
            reduced.compare(Mode::Counted,{middle,middle,3});
            reduced.compare(Mode::Counted,{n+1});
        }
        for(auto* x:{&f,&reduced}){
            ensure(x->pool.stats().readbackBytes==x->frames*8ull*pixels+4ull*x->statusWords,
                   "unexpected command or count readback");
            frames+=x->frames;statusWords+=x->statusWords;
        }
    }
    std::cout<<"verified_frames="<<frames<<" status_words="<<statusWords
             <<" command_readbacks=0 count_readbacks=0\n";
    if(measure&&profile.multiDrawIndirect)for(bool indexed:{false,true}){
        for(U capacity:{4u,256u,4096u}){
            if(capacity>limits.maxDrawIndirectCount)continue;
            Fixture f(graphics,writer,validator,profile,capacity,indexed);
            timing(f,capacity);
            if(capacity==4096)timing(f,64);
        }
    }
}
} // namespace

int main(int argc,char** argv)try{
    const bool timing=argc==2&&std::string_view(argv[1])=="--timing";
    studio::ensure(argc==1||timing,"expected --timing or no arguments");
    studio::Device vk;
    vk.init({},!timing,UINT32_MAX,14);
    run(vk,timing);
    vk.destroy();
    studio::ensure(!vk.validationErrors&&!vk.validationWarnings,"Vulkan diagnostics during draw batch");
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
