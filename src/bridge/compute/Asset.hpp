#pragma once
#include "contracts/generated/Outputs.hpp"
#include <filesystem>
#include <map>
#include <memory>

namespace studio::gpu::compute {
// Structural compatibility for push-only replacement. Requires a real edit.
bool constantsOnly(const wire::ComputePlan& before,const wire::ComputePlan& after);

// Immutable, content-addressed modules are admitted on the loading thread.
// A render set never depends on the source directory after preparation.
class TemporalAsset final {
    wire::TemporalKernel spec;
    std::vector<uint32_t> words;
    TemporalAsset(wire::TemporalKernel,std::vector<uint32_t>);
public:
    TemporalAsset(wire::TemporalKernel,const std::filesystem::path& program);
    static std::shared_ptr<const TemporalAsset> preset();
    void publish(const std::filesystem::path& program)const;
    const wire::TemporalKernel& plan()const noexcept{return spec;}
    const std::vector<uint32_t>& code()const noexcept{return words;}
};

class Asset final {
    using Data=std::shared_ptr<const std::vector<uint32_t>>;
    std::map<std::string,Data,std::less<>> blocks;
    wire::ComputePlan spec;
    std::map<std::string,std::vector<uint32_t>,std::less<>> binaries;
public:
    Asset(wire::ComputePlan,const std::filesystem::path& program);
    void publish(const std::filesystem::path& program)const;
    // Cold preparation. The execution owns initial data independently of
    // the program file and can therefore be retained across a scalar edit.
    Data initial(const auto& r)const{
        if(r.blob)return blocks.at(r.blob->sha256);
        if(r.words)return std::make_shared<const std::vector<uint32_t>>(*r.words);
        return {};
    }
    const wire::ComputePlan& plan()const noexcept{return spec;}
    const std::vector<uint32_t>& code(const wire::ComputeKernel& node)const{return binaries.at(node.module);}
};
}
