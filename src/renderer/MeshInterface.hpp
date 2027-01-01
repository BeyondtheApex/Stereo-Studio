#pragma once
#include "Compiled.hpp"
#include "RecordLayout.hpp"
#include <algorithm>
#include <bit>
#include <unordered_set>

namespace studio::render {
// Additional stage limits not reported by the generic descriptor reflector.
// The payload and all execution modes come directly from the final SPIR-V.
struct MeshInterface {
    using Grid=std::array<uint32_t,3>;
    struct Stage {
        Grid local{};
        uint64_t shared{};
        RecordLayout::Layout payload;
    };
    Stage mesh,task;
    Grid emitted{};
    uint32_t vertices{},primitives{};
    uint64_t vertexSlots{},primitiveSlots{};
    bool viewDependent{};

    static bool fits(Grid groups,uint32_t total=UINT32_MAX,const uint32_t* axis=nullptr){
        for(size_t i=0;i<groups.size();++i){
            auto n=groups[i];
            if(!n||n>total||(axis&&n>axis[i]))return false;
            total/=n;
        }
        return true;
    }
    void read(Stage& stage,const Shader& program,const wire::RenderDraw& d,bool producer){
        RecordLayout abi(d.name);
        std::unordered_set<uint32_t> indices,perPrimitive;
        std::optional<wire::RenderTopology> topology;
        std::unordered_map<uint32_t,uint32_t> ceilings;
        auto known=[&](uint32_t id){return ceilings.contains(id)||abi.constants.contains(id);};
        auto bound=[&](uint32_t id){return ceilings.contains(id)?ceilings.at(id):abi.fixed(id);};
        abi.inspect(program.words,[&](SpvOp code,RecordLayout::Words op){
            switch(code){
            case SpvOpExecutionMode:
                abi.require(op.size()>=3,"invalid execution mode");
                switch(SpvExecutionMode(op[2])){
                case SpvExecutionModeLocalSize:
                    abi.require(op.size()==6,"invalid local size");
                    stage.local={op[3],op[4],op[5]};break;
                case SpvExecutionModeOutputVertices:
                    abi.require(!producer&&op.size()==4,"invalid vertex count");
                    vertices=op[3];break;
                case SpvExecutionModeOutputPrimitivesEXT:
                    abi.require(!producer&&op.size()==4,"invalid primitive count");
                    primitives=op[3];break;
                case SpvExecutionModeOutputTrianglesEXT:topology=wire::RenderTopology::Triangles;break;
                case SpvExecutionModeOutputLinesEXT:topology=wire::RenderTopology::Lines;break;
                case SpvExecutionModeOutputPoints:topology=wire::RenderTopology::Points;break;
                default:break;
                }
                break;
            case SpvOpDecorate:
                abi.require(op.size()>=3,"invalid mesh decoration");
                if(op[2]==SpvDecorationPerPrimitiveEXT)perPrimitive.insert(op[1]);
                if(op[2]==SpvDecorationBuiltIn&&op.size()==4){
                    if(op[3]>=SpvBuiltInPrimitivePointIndicesEXT&&op[3]<=SpvBuiltInPrimitiveTriangleIndicesEXT)
                        indices.insert(op[1]);
                    if(op[3]==SpvBuiltInViewIndex)viewDependent=true;
                }
                break;
            case SpvOpVariable:
                abi.require(op.size()>=4,"invalid variable");
                if(op[3]==SpvStorageClassTaskPayloadWorkgroupEXT){
                    abi.require(!stage.payload.bytes,"duplicate payload");
                    stage.payload=abi.layout(abi.value(op));
                }
                if(op[3]==SpvStorageClassWorkgroup)stage.shared+=abi.layout(abi.value(op)).bytes;
                if(op[3]==SpvStorageClassOutput&&!indices.contains(op[2])){
                    const auto value=abi.value(op);
                    abi.require(!producer&&abi.types.contains(value),"invalid mesh output");
                    const auto array=abi.types.at(value);
                    const bool primitive=perPrimitive.contains(op[2]);
                    abi.require(array.size()==4&&SpvOp(array[0]&0xffff)==SpvOpTypeArray&&
                        abi.fixed(array[3])==(primitive?primitives:vertices),"mesh output array");
                    // Count whole locations, including built-ins. Primitive
                    // index outputs do not consume attribute storage.
                    auto& slots=primitive?primitiveSlots:vertexSlots;
                    slots+=(uint64_t(abi.layout(array[2]).bytes)+15)/16;
                }
                break;
            case SpvOpSelect:
                // Propagate a finite bound through task-side visibility tests.
                if(producer&&op.size()==6&&known(op[4])&&known(op[5]))
                    ceilings.emplace(op[2],std::max(bound(op[4]),bound(op[5])));
                break;
            case SpvOpEmitMeshTasksEXT:
                abi.require(producer&&op.size()>=4&&!emitted[0],"expected one mesh dispatch");
                emitted={bound(op[1]),bound(op[2]),bound(op[3])};
                abi.require(fits(emitted),"invalid emitted mesh grid");
                break;
            case SpvOpSetMeshOutputsEXT:
                abi.require(!producer&&op.size()==3&&
                    (!abi.constants.contains(op[1])||abi.fixed(op[1])<=vertices)&&
                    (!abi.constants.contains(op[2])||abi.fixed(op[2])<=primitives),"mesh output bounds");
                break;
            default:break;
            }
        });
        abi.require(fits(stage.local),"invalid local grid");
        abi.require(producer?fits(emitted):topology==d.topology&&vertices&&primitives,"invalid mesh outputs or topology");
    }
    MeshInterface(const Pass& pass,const wire::RenderDraw& d){
        if(!fits(d.mesh->groups))throw std::invalid_argument(d.name+" invalid mesh group ceiling");
        if(pass.task)read(task,*pass.task,d,true);
        read(mesh,*pass.first,d,false);
        if(task.payload.signature!=mesh.payload.signature)
            throw std::invalid_argument(d.name+" incompatible task payload");
    }
    void admit(const gpu::MeshSupport& support,const wire::RenderDraw& d)const{
        const auto& l=support.limits;
        const auto payload=mesh.payload.bytes;
        const bool producer=bool(d.mesh->task);
        auto check=[&](bool ok,const char* reason){
            if(!ok)throw std::invalid_argument(d.name+" "+reason);
        };
        support.validate(d.mesh->groups,producer);
        if(producer){
            support.validate(emitted,false);
            check(fits(task.local,l.maxTaskWorkGroupInvocations,l.maxTaskWorkGroupSize),"task local size limit");
            check(payload<=l.maxTaskPayloadSize&&task.shared<=l.maxTaskSharedMemorySize&&
                task.shared+payload<=l.maxTaskPayloadAndSharedMemorySize,"task memory limit");
        }
        check(fits(mesh.local,l.maxMeshWorkGroupInvocations,l.maxMeshWorkGroupSize),"mesh local size limit");
        check(mesh.shared<=l.maxMeshSharedMemorySize&&mesh.shared+payload<=l.maxMeshPayloadAndSharedMemorySize,
            "mesh shared memory limit");
        check(vertices<=l.maxMeshOutputVertices&&primitives<=l.maxMeshOutputPrimitives&&
            (vertexSlots+primitiveSlots)*4<=l.maxMeshOutputComponents,"mesh output limit");
        check(!d.mask||(support.enabled.multiview&&std::bit_width(d.mask)<=l.maxMeshMultiviewViewCount),
            "mesh multiview limit");
        // If the shader consumes ViewIndex, reserve all outputs per view.
        const auto views=d.mask&&viewDependent?std::popcount(d.mask):1;
        auto padded=[](uint64_t n,uint64_t grain){return ((n+grain-1)/grain)*grain;};
        check(l.meshOutputPerVertexGranularity&&l.meshOutputPerPrimitiveGranularity,"mesh granularity");
        const auto bytes=16*views*(
            vertexSlots*padded(vertices,l.meshOutputPerVertexGranularity)+
            primitiveSlots*padded(primitives,l.meshOutputPerPrimitiveGranularity));
        check(bytes<=l.maxMeshOutputMemorySize&&bytes+payload<=l.maxMeshPayloadAndOutputMemorySize,
            "mesh output storage limit");
    }
};
}
