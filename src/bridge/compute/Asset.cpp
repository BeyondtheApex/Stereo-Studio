#include "Asset.hpp"
#include "Reflection.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include "core/Document.hpp"
#include "core/Words.hpp"
#include <chrono>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace studio::gpu::compute {
bool constantsOnly(const wire::ComputePlan& before,const wire::ComputePlan& after){
    if(before.steps.size()!=after.steps.size())return false;
    bool changed=false;
    for(size_t i=0;i<after.steps.size();++i){
        const auto& a=before.steps[i];
        const auto& b=after.steps[i];
        const auto* next=std::get_if<wire::ComputeKernel>(&b.value);
        if(!next){
            if(a!=b)return false;
            continue;
        }
        const auto* prev=std::get_if<wire::ComputeKernel>(&a.value);
        if(!prev||!next->sameExceptParams(*prev))return false;
        if(next->params==prev->params)continue;
        if(!next->params||!prev->params||next->params->size()!=prev->params->size())return false;
        changed=true;
    }
    // Do not even walk the bulk initialization words until the steps match.
    return changed&&after.sameExceptSteps(before);
}

namespace {
#ifdef STUDIO_SAMPLING_PRESET
#include "sampling.inc"
#endif
namespace fs=std::filesystem;
fs::path modulePath(const fs::path& file){
    return file.parent_path()/".studio"/"compute";
}
std::vector<uint32_t> readModule(const fs::path& file,const auto& kernel){
    const auto& key=kernel.module;
    if(key.size()!=64||key.find_first_not_of("0123456789abcdef")!=std::string::npos)
        throw std::invalid_argument("Invalid module digest for "+kernel.name);
    return readShader(modulePath(file)/(key+".spv"),key,kernel.name);
}
void publishFile(const fs::path& folder,const std::string& key,const std::vector<uint32_t>& words,bool shader){
    const auto target=folder/(key+(shader?".spv":".bin"));
    if(!fs::exists(target)){
        const auto id=std::chrono::steady_clock::now().time_since_epoch().count();
        const auto pending=folder/(key+"."+std::to_string(id)+".tmp");
        std::ofstream out(pending,std::ios::binary|std::ios::noreplace);
        if(!out)throw std::runtime_error("Cannot create compute asset");
        out.write(reinterpret_cast<const char*>(words.data()),std::streamsize(words.size()*4));
        out.close();
        std::error_code ec;
        if(out)fs::rename(pending,target,ec);
        if(!out||ec){
            fs::remove(pending);
            if(!fs::exists(target))throw std::runtime_error("Cannot publish compute asset");
        }
    }
    if(shader)readShader(target,key,key);
    else readWordFile(target,key,key,uint32_t(words.size()));
}
}
TemporalAsset::TemporalAsset(wire::TemporalKernel kernel,std::vector<uint32_t> code):
    spec(std::move(kernel)),words(std::move(code)){
    for(size_t i=0;i<spec.streams.size();++i){
        const auto& s=spec.streams[i];
        for(size_t j=0;j<i;++j)
            if(spec.streams[j].source==s.source||spec.streams[j].name==s.name)
                throw std::invalid_argument("Duplicate temporal stream "+s.name);
    }
    reflect(words,spec);
}
TemporalAsset::TemporalAsset(wire::TemporalKernel kernel,const fs::path& file):
    TemporalAsset(kernel,readModule(file,kernel)){}
std::shared_ptr<const TemporalAsset> TemporalAsset::preset(){
#ifdef STUDIO_SAMPLING_PRESET
    static const auto embedded=std::shared_ptr<const TemporalAsset>(
        new TemporalAsset(core::Document::decode<wire::TemporalKernel>(std::string_view(defaultSpec)),
                          std::vector<uint32_t>(std::begin(defaultModule),std::end(defaultModule))));
    return embedded;
#else
    throw std::invalid_argument("This player was built without the optional sampling preset");
#endif
}
void TemporalAsset::publish(const fs::path& program)const{
    const auto folder=modulePath(program);
    fs::create_directories(folder);
    publishFile(folder,spec.module,words,true);
}
void Asset::publish(const fs::path& program)const{
    const auto folder=modulePath(program);
    if(!binaries.empty()||!blocks.empty())fs::create_directories(folder);
    for(const auto& [key,words]:binaries)publishFile(folder,key,words,true);
    for(const auto& [key,words]:blocks)publishFile(folder,key,*words,false);
}
Asset::Asset(wire::ComputePlan plan,const std::filesystem::path& file):spec(std::move(plan)){
    const auto folder=modulePath(file);
    auto load=[&](const auto& item){
        if(!item.blob)return;
        const auto& key=item.blob->sha256;
        const auto count=item.blob->wordCount;
        if(item.words||key.size()!=64||key.find_first_not_of("0123456789abcdef")!=std::string::npos)
            throw std::invalid_argument("Invalid or ambiguous word file for "+item.name);
        auto [slot,fresh]=blocks.try_emplace(key);
        if(fresh){
            const auto path=folder/(key+".bin");
            if(!std::filesystem::is_regular_file(path))
                throw std::invalid_argument("Missing word file for "+item.name);
            slot->second=std::make_shared<const std::vector<uint32_t>>(readWordFile(path,key,item.name,count));
        }else if(slot->second->size()!=count)
            throw std::invalid_argument("Conflicting word file sizes for "+item.name);
    };
    for(const auto& b:spec.buffers)load(b);
    if(spec.images)for(const auto& im:*spec.images)load(im);
    for(const auto& step:spec.steps)if(const auto* kernel=std::get_if<wire::ComputeKernel>(&step.value)){
        const auto& key=kernel->module;
        if(!binaries.contains(key))binaries.emplace(key,readModule(file,*kernel));
    }
}
}
