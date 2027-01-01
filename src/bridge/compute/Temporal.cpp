#include "Temporal.hpp"
#include <algorithm>
#include <bit>
#include <stdexcept>

namespace studio::gpu::compute {
namespace {
size_t wordCount(const wire::TemporalKernel& k){
    return 1+k.streams.size()+(k.params?k.params->size():0);
}
Pipeline compile(VkDevice device,const VkPhysicalDeviceLimits& limits,const TemporalAsset& asset){
    const auto& k=asset.plan();
    std::vector<Use> uses(3*k.streams.size(),Use::StorageRead);
    for(size_t i=2;i<uses.size();i+=3)uses[i]=Use::StorageWrite;
    return {device,limits,{asset.code(),k.entry,{k.threads,1,1},uses,uint32_t(wordCount(k)*sizeof(uint32_t))}};
}
}
Temporal::Slot::Slot(const Pipeline& kernel,const wire::TemporalKernel& k):
    dispatch(kernel),words(wordCount(k)),map(3*k.streams.size()),uses(map.size()){
    if(k.params)std::ranges::copy(*k.params,words.begin()+1+k.streams.size());
}
Temporal::Temporal(VkDevice device,const VkPhysicalDeviceLimits& limits,
                   std::shared_ptr<const TemporalAsset> program,uint32_t frames):
    asset(std::move(program)),
    pipeline(asset&&frames?compile(device,limits,*asset):throw std::invalid_argument("Missing temporal plan or slots")){
    slots.reserve(frames);
    while(frames--)slots.emplace_back(pipeline,asset->plan());
}
TemporalWork Temporal::add(Graph& graph,uint32_t index,float phase,std::span<const StreamPair> inputs){
    auto& slot=slots.at(index);
    if(!(phase>=0&&phase<1)||inputs.size()!=asset->plan().streams.size())
        throw std::invalid_argument("Invalid temporal fraction or stream count");
    slot.words[0]=std::bit_cast<uint32_t>(phase);
    uint64_t total=0;
    uint32_t used=0;
    for(size_t i=0;i<inputs.size();++i){
        const auto& input=inputs[i];
        const bool live=input.records!=0;
        if(live!=bool(input.previous)||live!=bool(input.current)||live!=bool(input.output))
            throw std::invalid_argument("Incomplete temporal stream");
        // A zero count skips the entire shader branch. Give the descriptors
        // a complete live triple of the correct access classes nonetheless.
        const uint32_t first=live?used:0;
        for(unsigned j=0;j<3;++j)slot.map[3*i+j]=first+j;
        slot.words[i+1]=input.records;
        total+=input.records;
        if(!live)continue;
        slot.uses[used++]={input.previous,Use::StorageRead};
        slot.uses[used++]={input.current,Use::StorageRead};
        slot.uses[used++]={input.output,Use::StorageWrite};
    }
    if(!total)return {};
    if(total>UINT32_MAX)throw std::invalid_argument("Temporal stream index overflow");
    const auto groups=pipeline.groupsForElements(total);
    const auto updated=slot.dispatch.add(graph,asset->plan().name.c_str(),
        std::span(slot.uses).first(used),slot.map,slot.words,groups);
    return {groups[0],updated};
}
} // namespace studio::gpu::compute
