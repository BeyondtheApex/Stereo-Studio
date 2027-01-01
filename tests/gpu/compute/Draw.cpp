#include "gpu/compute/Draw.hpp"
#include "gpu/graph/Transfers.hpp"
#include "../TestFrame.hpp"
#include "../StereoTriangle.hpp"
#include "Timer.hpp"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <iostream>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::test;
using namespace studio::gpu::compute;
using U=std::uint32_t;
constexpr U code[]{
#include "test_compute_generateDraw.inc"
};
constexpr std::array access{Use::StorageRead,Use::StorageWrite,Use::StorageWrite};
constexpr auto storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
constexpr auto indirect=VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
constexpr auto indexUsage=VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
constexpr U indexCount=3073,words=9;
constexpr DrawLimits limits{7,2};
constexpr VkExtent2D size{16,16};
constexpr VkFormat format=VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkImageUsageFlags renderUsage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

struct Case {
    bool indexed{};
    U count=3,instances=1,first{};
    std::int32_t offset{};
    U firstInstance{},base{},fault=UINT32_MAX,value{},status{};
};
constexpr Case cases[]{
    {},
    {.instances=2,.first=4},
    {.instances=0},
    {.count=0,.first=7},
    {.first=5,.status=1},
    {.first=UINT32_MAX,.status=1},
    {.count=UINT32_MAX,.first=1,.status=1},
    {.instances=3,.status=1},
    {.firstInstance=1,.status=1},
    {.indexed=true,.first=1},
    {.indexed=true,.instances=2,.first=1,.offset=4},
    {.indexed=true,.first=1,.offset=-1,.base=1},
    {.indexed=true,.first=1,.offset=-100,.base=100},
    {.indexed=true,.first=1,.offset=-16777213,.base=16777213},
    {.indexed=true,.count=0,.first=indexCount,.offset=INT32_MIN},
    {.indexed=true,.instances=0,.first=1},
    {.indexed=true,.first=1,.fault=3072,.value=99},
    {.indexed=true,.count=3072,.first=1},
    {.indexed=true,.count=3072,.first=1,.fault=3072,.value=7,.status=2},
    {.indexed=true,.first=1,.offset=-1,.status=2},
    {.indexed=true,.first=1,.offset=5,.status=2},
    {.indexed=true,.first=1,.offset=INT32_MIN,.status=2},
    {.indexed=true,.first=1,.offset=INT32_MAX,.status=2},
    {.indexed=true,.first=1,.offset=-16777216,.base=16777216,.status=2},
    {.indexed=true,.first=1,.offset=1,.fault=2,.value=UINT32_MAX,.status=2},
    {.indexed=true,.first=1,.firstInstance=1,.status=1},
    {.indexed=true,.first=1,.fault=2,.value=UINT32_MAX,.status=2},
    {.indexed=true,.count=UINT32_MAX,.first=1,.status=1},
    {.indexed=true,.first=indexCount-2,.status=1},
    {.indexed=true,.first=UINT32_MAX,.status=1},
    {.indexed=true,.instances=3,.first=1,.status=1}
};

using Clock=std::chrono::steady_clock;
double micros(Clock::time_point from,Clock::time_point to){
    return std::chrono::duration<double,std::micro>(to-from).count();
}
struct Sample {
    double checkUs,directUs,indirectUs;
    double guardBindUs,prepareUs,recordSubmitUs,waitUs;
    U barriers;
};
struct Fixture {
    Device& vk;
    StereoTriangle graphics;
    Resources pool;
    VkDeviceSize pad;
    U request,command,indices,checked;
    Image actual,reference;
    Buffer actualPixels,referencePixels;
    Timer guardTime,directTime,drawTime;
    std::optional<Dispatch> writer;
    std::array<std::optional<DrawGuard>,2> draws;
    Frame frame;
    U frames{};
    explicit Fixture(Device& device):
        vk(device),graphics(vk),pool(vk,1),
        pad(std::max<VkDeviceSize>(64,vk.props.limits.minStorageBufferOffsetAlignment)),
        request(pool.buffer(words*4,storage|VK_BUFFER_USAGE_TRANSFER_DST_BIT)),
        command(pool.buffer(pad+24,storage)),
        indices(pool.buffer(pad+4+indexCount*4,storage|indexUsage)),
        checked(pool.buffer(24,storage|indirect|VK_BUFFER_USAGE_TRANSFER_SRC_BIT)),
        actual(vk.image(size,format,renderUsage,2)),reference(vk.image(size,format,renderUsage,2)),
        guardTime(vk),directTime(vk),drawTime(vk),frame(vk){
        graphics.create(format,"draw.vert.spv","draw.frag.spv");
        auto fields=begin();
        const auto producer=fields.write;
        const auto raw=fields.raw;
        const auto safe=fields.safe;
        const auto idx=fields.index;
        auto& g=frame.graph;
        Pipeline p(vk.dev,vk.props.limits,Module{code,"generateDraw",{64,1,1},access,0});
        writer.emplace(p,g,producer,std::span<const U>{},p.groupsForElements(indexCount+1));
        DrawValidator validate(vk.dev,vk.props.limits);
        auto single=raw;
        single.bytes=16;
        draws[0].emplace(validate,g,single,safe,limits);
        draws[1].emplace(validate,g,raw,safe,limits,idx);

        auto bad=single;
        bad.offset-=1;
        rejects([&]{DrawGuard x(validate,g,bad,safe,limits);},"misaligned command accepted");
        rejects([&]{DrawGuard x(validate,g,single,safe,limits,idx);},"short indexed command accepted");
        rejects([&]{DrawGuard x(validate,g,raw,safe,limits);},"oversized command accepted");
        rejects([&]{DrawGuard x(validate,g,single,safe,{0,1});},"zero vertex capacity accepted");
        rejects([&]{DrawGuard x(validate,g,single,safe,{1,0});},"zero instance capacity accepted");
        auto shortSafe=safe;
        shortSafe.bytes=20;
        rejects([&]{DrawGuard x(validate,g,single,shortSafe,limits);},"missing status accepted");
        auto shortIndices=idx;
        shortIndices.bytes-=2;
        rejects([&]{DrawGuard x(validate,g,raw,safe,limits,shortIndices);},"fractional indices accepted");
        rejects([&]{DrawGuard x(validate,g,raw,safe,limits,Binding{raw.resource,Use::Index});},
                "missing index usage accepted");
        draws[1]->add(g);
        rejects([&]{g.compile();},"uninitialized command and indices accepted");
        pool.cancel();
    }
    struct Inputs {
        std::array<Binding,3> write;
        Binding raw,safe,index;
    };
    Inputs begin(){
        auto& g=frame.graph;
        g.reset();
        pool.begin(g,0);
        const auto a=pool.bind(request),b=pool.bind(command),c=pool.bind(indices),d=pool.bind(checked);
        return {{Binding{a,Use::StorageRead},Binding{b,Use::StorageWrite,pad,24},
                 Binding{c,Use::StorageWrite,pad,(indexCount+1)*4}},
                {b,Use::Indirect,pad+4,20},{d,Use::StorageWrite},{c,Use::Index,pad+4,indexCount*4}};
    }

    Sample run(Case sample,bool directFirst){
        const auto start=Clock::now();
        auto fields=begin();
        auto& g=frame.graph;
        if(!sample.indexed)fields.raw.bytes=16;
        const std::array<U,words> payload{
            sample.count,sample.instances,sample.first,
            sample.indexed?std::bit_cast<U>(sample.offset):sample.firstInstance,
            sample.firstInstance,sample.base,sample.fault,sample.value,indexCount
        };
        pool.upload(fields.write[0].resource,std::as_bytes(std::span(payload)));
        writer->add(g,"GPU-generated command and indices",fields.write);
        guardTime.stamp(g,false);
        std::array bindings{fields.raw,fields.safe,fields.index};
        const auto binding=Clock::now();
        auto draw=draws[U(sample.indexed)]->add(g,std::span(bindings).first(sample.indexed?3:2));
        const auto bound=Clock::now();
        guardTime.stamp(g,true);
        ensure(draw.arguments.bytes==fields.raw.bytes&&draw.status.offset==20&&draw.status.bytes==4,
               "unexpected checked draw layout");
        auto indexView=g.resolve(fields.index);
        auto render=[&](bool direct){
            auto& timer=direct?directTime:drawTime;
            auto& image=direct?reference:actual;
            auto id=gpu::bind(g,direct?"Direct image":"Indirect image",image,Owner::Slot);
            std::array<Binding,4> uses{};
            size_t n=0;
            uses[n++]={id,Use::Color};
            if(!direct)draw.reads([&](Binding b){uses[n++]=b;});
            else if(draw.indices)uses[n++]=*draw.indices;
            timer.stamp(g,false);
            g.task(direct?"Reference draw":"Checked draw",Kind::Graphics,std::span(uses).first(n),
                [this,direct,sample,indexView,draw](VkCommandBuffer cmd){
                    graphics.record(cmd,direct?reference:actual,[&](VkCommandBuffer c){
                        if(!direct)draw.record(c);
                        else if(sample.status==0){
                            if(sample.indexed){
                                vkCmdBindIndexBuffer(c,indexView.handle,indexView.offset,VK_INDEX_TYPE_UINT32);
                                vkCmdDrawIndexed(c,sample.count,sample.instances,sample.first,sample.offset,0);
                            }else vkCmdDraw(c,sample.count,sample.instances,sample.first,0);
                        }
                    });
                });
            timer.stamp(g,true);
            gpu::readPixels(g,vk,id,direct?referencePixels:actualPixels,"Compare both views");
        };
        render(directFirst);
        render(!directFirst);
        auto flag=pool.readback(draw.status.resource,draw.status.bytes,draw.status.offset);
        const auto prepared=Clock::now();
        frame.submit(pool);
        const auto submitted=Clock::now();
        frame.finish(pool,0);
        const auto ready=Clock::now();
        auto bytes=pool.read(flag);
        U status{};
        ensure(bytes.size()==sizeof(status),"status length");
        std::memcpy(&status,bytes.data(),sizeof(status));
        if(status!=sample.status)
            throw std::runtime_error("unexpected status "+std::to_string(status)+" on frame "+std::to_string(frames));
        actualPixels.invalidate();
        referencePixels.invalidate();
        const U pixels=size.width*size.height;
        ensure(actualPixels.bytes==pixels*8&&referencePixels.bytes==actualPixels.bytes,"stereo pixel count");
        ensure(std::memcmp(actualPixels.mapped,referencePixels.mapped,actualPixels.bytes)==0,
               "checked draw does not match direct reference");
        auto values=static_cast<const unsigned char*>(referencePixels.mapped);
        const bool visible=sample.count&&sample.instances&&!sample.status;
        for(U i=0;i<2*pixels;++i){
            auto rgba=values+4*i;
            bool good=rgba[0]==(visible&&i<pixels?255:0)&&rgba[1]==(visible&&i>=pixels?255:0)&&
                      rgba[2]==0&&rgba[3]==(visible?255:0);
            if(!good)throw std::runtime_error("unexpected eye coverage on frame "+std::to_string(frames));
        }
        ++frames;
        return {guardTime.readUs(),directTime.readUs(),drawTime.readUs(),micros(binding,bound),
                micros(start,prepared),micros(prepared,submitted),micros(submitted,ready),g.stats().bufferBarriers};
    }
};

void cost(Fixture& f,const char* name,Case workload){
    std::vector<Sample> samples;
    for(U i=0;i<69;++i){
        auto s=f.run(workload,(i%2)==0);
        if(i>=4)samples.push_back(s);
    }
    auto median=[&](auto member){
        std::ranges::sort(samples,{},member);
        return samples[samples.size()/2].*member;
    };
    std::cout<<name<<" samples="<<samples.size()<<" guard_us="<<median(&Sample::checkUs)
             <<" direct_draw_us="<<median(&Sample::directUs)
             <<" indirect_draw_us="<<median(&Sample::indirectUs)
             <<" guard_bind_us="<<median(&Sample::guardBindUs)<<" prepare_us="<<median(&Sample::prepareUs)
             <<" record_submit_us="<<median(&Sample::recordSubmitUs)<<" wait_us="<<median(&Sample::waitUs)
             <<" buffer_barriers="<<median(&Sample::barriers)<<'\n';
}
void run(Device& vk,bool timing){
    Fixture f(vk);
    for(auto sample:cases)f.run(sample,(f.frames%2)==0);
    if(timing){
        cost(f,"draw",Case{});
        cost(f,"indexed3",Case{.indexed=true,.first=1});
        cost(f,"indexed3072",Case{.indexed=true,.count=3072,.first=1});
    }
    const auto& stats=f.pool.stats();
    ensure(stats.readbackBytes==4*f.frames,"unexpected argument readback");
    std::cout<<"draw_cases="<<std::size(cases)<<" frames="<<f.frames<<" views=2 command_readbacks=0"
             <<" status_bytes="<<stats.readbackBytes<<" allocated_bytes="<<stats.allocatedBytes
             <<" upload_bytes="<<stats.uploadBytes<<" cache_hits="<<f.frame.graph.stats().cacheHits<<'\n';
}
} // namespace

int main(int argc,char** argv)try{
    const bool timing=argc==2&&std::string_view(argv[1])=="--timing";
    studio::ensure(argc==1||timing,"expected --timing or no arguments");
    studio::Device vk;
    vk.init({},!timing,UINT32_MAX,14);
    run(vk,timing);
    vk.destroy();
    studio::ensure(!vk.validationErrors&&!vk.validationWarnings,"Vulkan diagnostics during draw validation");
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
