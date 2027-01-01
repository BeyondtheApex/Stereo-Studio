#pragma once
#include "Plan.hpp"
#include "Sampling.hpp"
#include "gpu/ImageShape.hpp"
#include <array>
#include <map>

namespace studio::render {
namespace modules {struct ExternalPlan;}
inline gpu::ImageShape imageShape(const wire::RenderResource& r){
    return {r.depth.value_or(0),r.cube.value_or(false)};
}
inline gpu::ImageShape outputShape(const wire::RenderResource& r,const wire::RenderSlice& s){
    auto shape=imageShape(r);
    if(shape.depth)shape.depth=shape.slices(s.mip);
    shape.cube=shape.cube&&s.first%6==0&&s.count%6==0;
    return shape;
}
inline uint32_t imageLevels(const wire::RenderResource& r,const wire::RenderSlice& s){
    return s.levels.value_or(r.external?r.mips-s.mip:1u);
}
inline bool compatibleSample(const Input& in,const wire::RenderResource& r,VkFormat format){
    const auto& v=in.sample;
    const auto level=v.firstMip;
    if(level&&(!r.streamMips.value_or(false)||level>=r.mips))return false;
    auto shape=imageShape(r);
    if(shape.depth)shape.depth=shape.slices(level);
    return !in.view.handle&&v.view&&v.image&&v.format==format&&
        v.extent.width==std::max(1u,r.width>>level)&&v.extent.height==std::max(1u,r.height>>level)&&
        v.shape==shape&&v.layers==r.layers&&v.mips==r.mips-level&&v.samples==r.samples;
}
struct Argument {
    wire::RenderSlice slice{};
    VkDescriptorType type{};
    uint32_t sampler{};
    VkImageViewType imageType{};
    VkShaderStageFlags stages{};
    uint32_t binding{};
    // One argument per initialized descriptor. The layout and allocated
    // set may additionally cover an unreferenced, partially bound tail.
    uint32_t element{},descriptorCount{1},activeCount{1},allocationCount{1};
    VkDescriptorBindingFlags flags{};
    bool table{},runtimeTable{},graphBinding{};
    gpu::Use use{};
    uint32_t stride{},minimum{};
    bool multisampled{},unsignedTexels{},comparison{},linear{};
    VkFormat storageFormat{};
    uint32_t acceleration{UINT32_MAX};
};
struct SamplePair {
    uint32_t image{},sampler{};
    bool comparison{};
    bool operator==(const SamplePair&)const=default;
};
struct Shader {
    std::vector<uint32_t> words;
    std::vector<SamplePair> pairs;
    std::array<uint32_t,3> local{};
    bool drawParameters{};
    bool rayQuery{};
};
struct MeshInterface;
struct Pass {
    uint32_t index{};
    const std::string& name(const wire::RendererIR& ir)const{
        return std::visit([](const auto& step)->const std::string&{return step.name;},ir.steps.at(index).value);
    }
    std::shared_ptr<const modules::ExternalPlan> extension;
    const Shader* first{};
    const Shader* second{};
    const Shader* task{};
    std::shared_ptr<const MeshInterface> mesh;
    const std::vector<uint32_t>* constants{};
    VkShaderStageFlags constantStages{};
    uint32_t bindingCount{},variableCount{};
    std::vector<VkVertexInputAttributeDescription> attributes;
    std::vector<Argument> arguments;
    // On slot reuse the ranges stay fixed, but graph ids never do. Aliased
    // descriptors can share a dependency while retaining separate writes.
    struct Root {uint32_t resource,acceleration;};
    struct Dynamic {uint32_t argument,port;};
    std::vector<Root> roots;
    std::vector<Dynamic> dynamic;
    std::vector<VkAccelerationStructureInstanceKHR> instances;
    gpu::RayRecords traceRecords;
    uint32_t attributeBytes{};
    bool rayQuery{};
    std::array<VkFormat,8> colorFormats{};
    VkFormat depthFormat{};
    bool sampledImageIndexing{};
    gpu::ImageFeatures images{};
    gpu::ArithmeticFeatures arithmetic{};
    VkExtent2D extent{};
    VkSampleCountFlagBits samples{VK_SAMPLE_COUNT_1_BIT};
};
struct Storage {
    VkFormat format{};
    uint32_t usage{};
    size_t initialBytes{};
    bool needed{};
    bool mutableData{};
    bool publish{},sharedQueue{};
    // Only a disjoint local lifetime in the same command stream may
    // refer to a previously allocated slot. No alias chains.
    uint32_t reuse=UINT32_MAX;
};
struct Plan::Data {
    wire::RendererIR ir;
    std::map<std::string,Shader> programs;
    std::vector<Sampling> samplers;
    std::vector<Storage> storage;
    // Optional logical lifetimes in IR step order, before physical aliasing.
    std::vector<gpu::Lifetime> logicalSteps;
    std::vector<Pass> work;
    std::vector<uint32_t> external;
    std::vector<uint32_t> importedScenes;
    RayRequirements rays{};
    gpu::MeshFeatures mesh{};
    uint32_t extensionCount{},submitCount{};
    gpu::ImageFeatures images{};
    gpu::ArithmeticFeatures arithmetic{};
    bool sampledImageIndexing{};
};
// Reflect a single host-owned command without creating a graph or resource.
void reflectCommand(Plan::Data&,Pass&,const std::filesystem::path&);
uint64_t freshSourceId();
gpu::Use accessOf(wire::RenderAccess);
VkShaderStageFlagBits stageOf(wire::RenderStage);
}
