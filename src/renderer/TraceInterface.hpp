#pragma once
#include "Compiled.hpp"
#include "RecordLayout.hpp"
#include <algorithm>

namespace studio::render {
// The public SPIRV-Reflect descriptor and push-constant API omits ray payloads,
// hit attributes and SBT operands. Inspect only those instructions at load.
// This ABI uses typed records made of 32-bit scalars, vectors and structs.
class TraceInterface {
    using Words=std::span<const uint32_t>;
    using Stage=wire::RenderStage;
    const wire::RenderTrace& trace;
    uint32_t offsets{},attributeBytes{};
    using Layout=RecordLayout::Layout;
    Layout payload,callable,attribute;
    void require(bool ok,const char* message)const{
        if(!ok)throw std::invalid_argument(trace.name+" "+message);
    }
    void variable(const RecordLayout& abi,Words op){
        require(op.size()>=4,"invalid variable");
        auto storage=SpvStorageClass(op[3]);
        Layout* expected=nullptr;
        switch(storage){
        case SpvStorageClassIncomingRayPayloadKHR:
        case SpvStorageClassRayPayloadKHR:expected=&payload;break;
        case SpvStorageClassIncomingCallableDataKHR:
        case SpvStorageClassCallableDataKHR:expected=&callable;break;
        case SpvStorageClassHitAttributeKHR:expected=&attribute;break;
        default:return;
        }
        auto actual=abi.layout(abi.value(op));
        require(actual.bytes&&(expected->signature.empty()||expected->signature==actual.signature),
                "incompatible ray payload, callable or hit attribute");
        *expected=std::move(actual);
        attributeBytes=std::max(attributeBytes,attribute.bytes);
    }
public:
    explicit TraceInterface(const wire::RenderTrace& t):trace(t){}
    void group(){attribute={};}
    void inspect(Words words,Stage stage){
        RecordLayout abi(trace.name);
        auto fixed=[&](uint32_t id){return abi.fixed(id);};
        abi.inspect(words,[&](SpvOp code,Words op){
            const auto length=op.size();
            switch(code){
            case SpvOpVariable:variable(abi,op);break;
            case SpvOpTraceRayKHR:
                require(length==12&&fixed(op[4])<16&&fixed(op[5])<16&&fixed(op[6])<trace.misses.size(),
                        "invalid miss index or SBT operands");
                require(stage==Stage::Generation||trace.recursion>=2,"nested TraceRay requires recursion");
                offsets|=1u<<fixed(op[4]);break;
            case SpvOpExecuteCallableKHR:
                require(length==3&&fixed(op[1])<trace.callables.size()&&stage!=Stage::Callable,
                        "invalid callable index or nested callable");
                break;
            default:break;
            }
        });
    }
    void check(Pass& pass,const wire::RendererIR& ir)const{
        if(auto& b=trace.budget){
            require(!b->payloadBytes||payload.bytes<=*b->payloadBytes,"payload budget");
            require(!b->callableBytes||callable.bytes<=*b->callableBytes,"callable data budget");
            require(!b->attributeBytes||attributeBytes<=*b->attributeBytes,"hit attribute budget");
        }
        pass.attributeBytes=attributeBytes;
        gpu::RayRecords groups{0,0};
        require(trace.hits.size()<=64,"too many hit records");
        for(size_t i=0;i<trace.hits.size();++i)
            (trace.hits[i].intersection?groups.bounds:groups.triangles)|=uint64_t(1)<<i;
        auto& allowed=pass.traceRecords;
        // Each BLAS contains one geometry, so geometryIndex is always zero.
        for(uint32_t i=0;i<16;++i)if(offsets&(1u<<i)){
            allowed.triangles&=groups.triangles>>i;
            allowed.bounds&=groups.bounds>>i;
        }
        require(allowed.triangles||allowed.bounds,"hit index outside the SBT");
        for(const auto& a:pass.arguments)if(a.acceleration!=UINT32_MAX){
            auto* build=std::get_if<wire::RenderBuild>(&ir.steps.at(a.acceleration).value);
            if(!build)continue; // The live published version is checked at admission.
            for(const auto& instance:build->instances){
                const bool boxes=build->meshes.at(instance.mesh).kind==wire::RenderGeometry::Aabbs;
                require(instance.record<64&&((boxes?allowed.bounds:allowed.triangles)&(uint64_t(1)<<instance.record)),
                        "instance incompatible with hit groups");
            }
        }
    }
};
}
