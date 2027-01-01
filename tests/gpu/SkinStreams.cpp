#include "bridge/scene/SkinBatch.hpp"
#include <filesystem>
#include <iostream>

namespace {
using namespace studio;
using Bytes=std::vector<std::uint8_t>;

void ranges(){
    Bytes a{1,2,3,4},copy=a,shorter{1,2,3},tail{4};
    SkinStreams::Ranges original,same,split,padded;
    original.add(a);same.add(copy);split.add(shorter);split.add(tail);
    padded.add(shorter);padded.zero(1);
    ensure(original==same&&original!=split&&split!=padded,"Spans with different boundaries compared equal");
    copy.back()=0;
    ensure(original!=same,"Missed a changed final byte");
    Bytes result(padded.bytes,0xff);
    padded.fill(result.data());
    ensure(result==copy,"Implicit padding was not cleared");
}

SkinStreams build(const std::filesystem::path& file){
    Character lead;
    lead.load(file);
    auto second=lead.instance();
    CastMember pair[]={{&lead,0},{&second,0}};
    VkPhysicalDeviceLimits limits{};
    limits.maxStorageBufferRange=UINT32_MAX;
    limits.maxComputeWorkGroupCount[0]=UINT32_MAX;
    SkinUpload upload;
    upload.plan(pair,limits);
    ensure(upload.imports.size()==1&&upload.rest.parts.size()==1&&upload.layout.poses.size()==2&&
           upload.layout.vertices==lead.vertices().size()*2,"Instance duplicated static geometry");
    return std::move(static_cast<SkinStreams&>(upload));
}
}

int main(int argc,char** argv)try{
    using namespace studio;
    ensure(argc==2,"Missing character path");
    ranges();
    auto active=build(argv[1]);
    auto next=build(argv[1]);
    std::weak_ptr<const CharacterAsset> first=active.imports.front();
    ensure(!first.expired()&&active.imports.front()!=next.imports.front(),"Expected two independent imports");
    ensure(active.rest==next.rest&&active.indices==next.indices&&active.shapes==next.shapes&&
           active.deltas==next.deltas&&active.corrections==next.corrections&&active.groups==next.groups,
           "Identical character streams were not reusable");
    ensure(!next.groups.empty(),"Missing instance offsets");
    ++next.groups.back().offsets.w;
    ensure(active.groups!=next.groups,"Aliased different instance offsets");
    auto n=active.rest.bytes;
    Bytes source(n),replacement(n);
    active.rest.fill(source.data());
    active=std::move(next);
    ensure(first.expired(),"Replacement retained the previous import");
    active.rest.fill(replacement.data());
    ensure(source==replacement,"Lost input after mutable actors were destroyed");
    std::cout<<"Static skin inputs, ownership, bytes and grouped instances PASS\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
