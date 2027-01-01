#include "bridge/scene/SceneRenderer.hpp"
#include "runtime/Jobs.hpp"
#include "runtime/Program.hpp"
#include "QueueGate.hpp"
#include <fstream>
#include <iostream>
#include <string_view>
#include <type_traits>

namespace {
using namespace studio;
using Prepared=SceneRenderer::Prepared;
static_assert(!std::is_copy_constructible_v<Prepared>&&std::is_nothrow_move_constructible_v<Prepared>);

template<class Operation>
void rejects(Operation operation,std::string_view match){
    try{operation();}
    catch(const std::runtime_error& error){
        if(std::string_view(error.what()).find(match)!=std::string_view::npos)return;
        throw;
    }
    throw std::runtime_error("Invalid prepared frame accepted");
}

void exercise(Device& gpu,const fs::path& root){
    Jobs jobs(0);
    SceneRenderer renderer(gpu,{320,180},512);
    auto program=Program::read(root/"authoring/studio.ir.json");
    Evaluation eval;
    program.init(eval);
    Character actor;
    actor.load(root/"assets/characters/studio.glb");
    actor.update(eval.pose);
    CastMember cast[]={{&actor,0}};
    renderer.prepareShaders(root/"spv",eval.graph);
    renderer.load(cast,eval.scene,jobs);
    renderer.finishShaders(true);
    ReadRequest request;
    request.version=1ull<<40;

    // Local metadata and cast references cease to exist before recording.
    auto snapshot=[&]{
        Scene scene=eval.scene;
        GraphPlan graph=eval.graph;
        graph.shadows=true;
        DrawState draw{&scene,scene.camera.views(16.f/9.f),&graph};
        draw.version=request.version;
        draw.resetHistory=true;
        return renderer.prepare(0,cast,draw);
    };
    auto submit=[&](Prepared& token){
        renderer.draw(std::move(token),{},request);
    };
    auto earlier=snapshot();
    renderer.resetHistory();
    rejects([&]{submit(earlier);},"Stale");
    earlier=snapshot();
    renderer.flush();
    rejects([&]{submit(earlier);},"Stale");
    earlier=snapshot();
    auto next=snapshot();
    rejects([&]{submit(earlier);},"Stale");
    auto frame=std::move(next);
    rejects([&]{submit(next);},"Stale");
    ++request.version;
    rejects([&]{submit(frame);},"differ");
    --request.version;
    ensure(request.version==frame.version(),"Lost prepared version");
    submit(frame);
    rejects([&]{submit(frame);},"Stale");
    rejects([&]{snapshot();},"not retired");
    renderer.flush();
    const auto reference=renderer.lastTiming();
    ensure(reference.draws>2&&reference.uploadBytes>0&&!reference.readbackBytes,"Invalid reference render");
    renderer.begin(0);
    auto second=snapshot();
    // Mutation after prepare must not update graph nodes or upload storage.
    actor=Character{};
    cast[0].character=nullptr;
    eval=Evaluation{};
    submit(second);
    renderer.flush();
    const auto after=renderer.lastTiming();
    ensure(after.draws==reference.draws&&after.uploadBytes==reference.uploadBytes&&
           after.readbackBytes==0&&after.frame==reference.frame+1,"Late access to mutable simulation state");
    std::cout<<"prepared draws="<<after.draws<<" upload="<<after.uploadBytes<<"\n";
}

void skinChange(Device& gpu,const fs::path& root){
    struct Data {
        fs::path dir=fs::temp_directory_path()/("studio-skin-"+std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
        Data(){ensure(fs::create_directory(dir),"Temporary skin test folder already exists");}
        ~Data(){
            std::error_code ec;
            for(auto file:{"test.glb","test.face.json","eye.png","eye-right.png"})fs::remove(dir/file,ec);
            fs::remove(dir,ec);
        }
    } files;
    auto contents=[](const fs::path& p){
        std::ifstream file(p,std::ios::binary);
        std::string data(std::istreambuf_iterator<char>(file),{});
        ensure(!data.empty(),"Missing skin fixture");
        return data;
    };
    const auto model=root/"assets/characters/studio.glb";
    fs::copy_file(model,files.dir/"test.glb");
    auto profile=contents(root/"assets/characters/studio.face.json");
    auto index=profile.find("1.50419");
    ensure(index!=std::string::npos,"Unexpected calibration");
    profile.replace(index,7,"1.52419");
    std::ofstream(files.dir/"test.face.json",std::ios::binary)<<profile;
    Jobs jobs(0);
    Character first,edited,other,third;
    first.load(model);edited.load(files.dir/"test.glb");other.load(model);
    third.load(model);
    const auto original=third.morphDeltas().data();
    auto ambiguous=profile;
    ambiguous.insert(ambiguous.find('{')+1,R"("ver\u0073ion":1,)");
    std::ofstream(files.dir/"test.face.json",std::ios::binary)<<ambiguous;
    bool duplicate=false;
    try{third.load(files.dir/"test.glb");}
    catch(const std::invalid_argument& e){duplicate=std::string_view(e.what())=="Duplicate program property";}
    ensure(duplicate&&third.morphDeltas().data()==original,"Ambiguous face replaced an admitted character");
    std::ofstream(files.dir/"test.face.json",std::ios::binary)<<profile;
    ensure(first.morphDeltas().size()!=edited.morphDeltas().size(),"No sparse skin change");
    auto program=Program::read(root/"authoring/studio.ir.json");
    Evaluation eval;program.init(eval);
    std::vector<float> values(first.morphWeights().size(),.8f);
    eval.pose.morphValues=values;
    first.update(eval.pose);edited.update(eval.pose);
    eval.pose.feet.x+=.52f;
    other.update(eval.pose);
    eval.pose.feet.x-=1.04f;
    third.update(eval.pose);
    CastMember cast[]={{&first,0},{&other,1},{&third,2}};
    auto owner=std::make_unique<SceneRenderer>(gpu,VkExtent2D{640,360},512);
    auto& renderer=*owner;
    renderer.prepareShaders(root/"spv",eval.graph);
    renderer.load(cast,eval.scene,jobs);
    renderer.finishShaders(true);
    ReadRequest request;request.stillFile=files.dir/"eye.png";
    uint64_t serial=0;
    auto draw=[&](bool output){
        const auto slot=uint32_t(serial%Frames);
        ensure(renderer.begin(slot),"Unexpected acquisition error");
        DrawState frame{&eval.scene,eval.scene.camera.views(16.f/9.f),&eval.graph};
        frame.version=request.version=(1ull<<40)|serial++;
        frame.resetHistory=true;
        request.still=output;
        renderer.draw(slot,cast,frame,{},request);
    };
    auto capture=[&]{
        draw(true);renderer.flush();
        return std::array{contents(request.stillFile),contents(files.dir/"eye-right.png")};
    };
    auto change=[&](Character& next,AssetUpdate mode=AssetUpdate::Actors){
        cast[0].character=&next;
        renderer.load(cast,eval.scene,jobs,mode);
    };
    const auto before=capture();
    {
        // Every frame slot is a real outstanding reader. No blocking drain,
        // early destruction, CPU mutation, or update of a live descriptor.
        gpu::test::QueueGate gate(gpu);gate.hold();
        for(unsigned i=0;i<Frames;++i)draw(false);
        const auto point=gpu.latest();
        change(edited);
        ensure(gpu.latest()==point+1,"Expected one immutable stream submission");
        gate.afterSubmit();gate.release();
    }
    const auto after=capture();
    ensure(before!=after,"No visible change in morph fixture");
    change(first);
    change(edited); // Retire the preceding update without a draw.
    ensure(after==capture(),"Rapid changes lost the edited streams");
    change(first);
    ensure(before==capture(),"Restore differs from the original eyes");
    change(edited,AssetUpdate::All); // Independent synchronous replacement.
    ensure(after==capture(),"Asynchronous skin differs from synchronous upload");
    change(first);
    ensure(before==capture(),"Restore failed after synchronous replacement");
    // Three independent imports now change at once. The shape table alone
    // exceeds the staging limit. Keep bounded sequential uploads in this case.
    Character nextOther,nextThird;
    nextOther.load(files.dir/"test.glb");nextThird.load(files.dir/"test.glb");
    nextThird.update(eval.pose);
    eval.pose.feet.x+=1.04f;
    nextOther.update(eval.pose);
    cast[1].character=&nextOther;cast[2].character=&nextThird;
    const auto old=gpu.latest();
    change(edited);
    ensure(gpu.latest()>old+1,"Oversized patch did not use bounded batches");
    const auto changedAll=capture();
    ensure(changedAll!=after,"Additional active actors were not visible");
    cast[1].character=&other;cast[2].character=&third;
    change(first);
    ensure(before==capture(),"Restore lost part of a multi-source upload");
    {
        // Fail a mandatory wait while a real update is held, then destroy
        // the renderer without a later frame. Both owners must be deferred.
        gpu::test::QueueGate gate(gpu);gate.hold();
        change(edited);
        bool expired=false;
        try{gpu.immediateFor(0,[](VkCommandBuffer){});}
        catch(const std::runtime_error&){expired=true;}
        ensure(expired&&gpu.failedSubmissions.status()==VK_TIMEOUT&&gpu.failedSubmissions.pending()==1,
               "Expected pending test command");
        owner.reset();
        ensure(gpu.failedSubmissions.pending()==2,"Pending skin update was released before completion");
        gate.afterSubmit();gate.release();
    }
    std::cout<<"skin update three busy slots, rapid restore, both eyes, oversized changes and failed wait PASS\n";
}
}
int main(int argc,char** argv)try{
    if(argc!=2)throw std::runtime_error("Pass the content directory");
    Device gpu;
    gpu.init({},true,UINT32_MAX,14);
    try{exercise(gpu,argv[1]);skinChange(gpu,argv[1]);}
    catch(...){gpu.destroy();throw;}
    gpu.destroy();
    ensure(gpu.teardown().released&&!gpu.failedSubmissions.pending(),"Deferred skin storage survived teardown");
    ensure(!gpu.validationErrors&&!gpu.validationWarnings,"Vulkan diagnostics in prepared stream");
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
