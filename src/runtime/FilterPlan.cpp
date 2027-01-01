#include "FilterPlan.hpp"
#include "Scene.hpp"
#include "ShaderBundle.hpp"
#include <span>
#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <string_view>

namespace studio {
namespace {
// Wire symbols are generated. These are the existing develop shader opcodes.
uint32_t effect(wire::GraphOp op){
    using Op=wire::GraphOp;
    switch(op){
    case Op::Glow:return Glow;
    case Op::Grade:return Grade;
    case Op::Film:return Film;
    case Op::Ink:return Ink;
    case Op::Custom:return Custom;
    case Op::Monochrome:return Monochrome;
    default:return 0;
    }
}
constexpr std::string_view letters="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
std::string_view kind(wire::FilterImage value){return wire::FilterImageNames[static_cast<size_t>(value)];}

struct Node {
    std::string id,op,kernel;
    wire::GraphOp code{};
    std::vector<std::string> inputs;
    std::string type;
    uint32_t divisor{1},reg{},uses{},state{};
};
struct Value {
    FilterTarget target{};
    std::string kernel;
    std::array<uint32_t,3> inputs{};
    uint32_t last{},slot{},use{};
};
// First compute liveness on logical outputs, then reuse like-formatted
// targets only after their last read. A pass can never overwrite an input.
// Both sinks survive until after all passes since a still and a preview can
// be produced together. At record time we can skip either exclusive branch.
std::shared_ptr<const FilterPlan> schedule(std::vector<Value>& values,uint32_t display,uint32_t capture){
    if(values.size()==1)return {};
    auto end=uint32_t(values.size());
    values[display].use|=ForDisplay;
    values[capture].use|=ForCapture;
    values[display].last=values[capture].last=end;
    for(auto i=end-1;i>0;--i){
        auto& v=values[i];
        ensure(v.use!=0,"Filter is disconnected from both outputs");
        for(auto input:v.inputs){
            values[input].use|=v.use;
            values[input].last=std::max(values[input].last,i);
        }
    }
    auto plan=std::make_shared<FilterPlan>();
    std::vector<uint32_t> busy;
    for(uint32_t i=1;i<end;++i){
        auto& v=values[i];
        uint32_t slot=0;
        while(slot<busy.size()&&(busy[slot]>=i||plan->targets[slot]!=v.target))++slot;
        if(slot==busy.size()){
            busy.push_back(0);
            plan->targets.push_back(v.target);
        }
        busy[slot]=v.last;v.slot=slot+1;
        auto& step=plan->steps.emplace_back();
        step.kernel=v.kernel;step.output=v.slot;step.use=v.use;
        for(size_t j=0;j<3;++j)step.inputs[j]=values[v.inputs[j]].slot;
    }
    plan->display=values[display].slot;plan->capture=values[capture].slot;
    return plan;
}
}
namespace {
void checkFilters(const StageFilters& filters){
    std::set<std::string> seen;
    for(const auto& [name,pass]:filters){
        auto file=name;
        for(char& c:file)if(c>='A'&&c<='Z')c=char(c+('a'-'A'));
        ensure(name==pass.name&&!name.empty()&&letters.contains(name.front())&&seen.insert(file).second,
               "Invalid or colliding filter name "+name);
    }
}
RasterAlgorithm compileAlgorithm(std::span<const wire::GraphNode> nodes,const StageFilters& filters,
                                  std::vector<std::string>* summary=nullptr){
    ensure(nodes.size()>=4&&nodes.size()<=45,"Invalid graph size");
    std::map<std::string,Node> lookup;
    std::map<std::string,size_t> counts;
    for(auto& raw:nodes){
        const auto& id=raw.id;
        ensure(!id.empty()&&id.size()<=64&&(letters.contains(id.front())||id.front()=='_')&&
            id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")==std::string::npos,
            "Invalid graph id");
        auto [it,unique]=lookup.try_emplace(id);
        ensure(unique,"Duplicate graph id "+id);
        auto& n=it->second;
        n.id=id;n.code=raw.op;
        auto index=uint32_t(n.code);
        ensure(index<std::size(wire::GraphOpNames),"Invalid graph operation");
        n.op=wire::GraphOpNames[index];
        counts[n.op]++;
        ensure(raw.inputs.size()<=3&&raw.kernel.has_value()==(n.op=="filter"),"Invalid graph node "+id);
        n.inputs=raw.inputs;
        if(n.op=="filter"){
            n.kernel=*raw.kernel;
            ensure(filters.contains(n.kernel),"Unknown filter "+n.kernel);
        }
    }
    for(auto op:{"skin","surface","capture","display"})ensure(counts[op]==1,std::string("Expected one ")+op);
    ensure(counts["shadow"]<=1&&counts["filter"]<=32,"Excess shadow or filter stages");
    RasterAlgorithm graph;graph.shadows=counts["shadow"]!=0;graph.count=0;graph.order.fill(0);
    std::vector<Value> values(1);
    uint32_t display=0,capture=0;
    std::function<void(Node&)> visit=[&](Node& n){
        ensure(n.state!=1,"Graph cycle at "+n.id);
        if(n.state==2)return;
        n.state=1;
        std::vector<Node*> src;
        for(auto& input:n.inputs){
            auto it=lookup.find(input);
            ensure(it!=lookup.end(),"Undefined graph input "+input);
            auto& node=it->second;
            visit(node);++node.uses;
            if(n.op!="filter")ensure(node.divisor==1,"Expected full resolution at "+n.id);
            src.push_back(&node);
        }
        auto has=[&](size_t i,const char* type){return i<src.size()&&src[i]->type==type;};
        bool valid=false;
        n.type=n.op;
        if(n.op=="skin")valid=src.empty();
        else if(n.op=="shadow")valid=src.size()==1&&has(0,"skin");
        else if(n.op=="surface"){
            valid=src.size()==1+unsigned(graph.shadows)&&has(0,"skin")&&(!graph.shadows||has(1,"shadow"));
            n.type="linear";
        }else if(n.op=="filter"){
            auto& k=filters.at(n.kernel);
            const auto& inputs=k.inputs;
            valid=src.size()==inputs.size();
            n.reg=uint32_t(values.size());
            n.divisor=k.divisor;n.type=kind(k.output);
            auto& v=values.emplace_back();
            v.kernel=n.kernel;v.target={n.divisor,n.type=="mask"};
            for(size_t i=0;i<src.size();++i){
                valid=valid&&kind(inputs[i])==src[i]->type;
                v.inputs[i]=src[i]->reg;
            }
        }else if(n.op=="capture"){
            valid=src.size()==1&&has(0,"linear");
            if(valid)capture=src[0]->reg;
        }else{
            valid=src.size()==1&&(has(0,"linear")||has(0,"post"));
            if(valid)n.reg=src[0]->reg;
            if(n.op=="display")display=n.reg;
            else{
                uint32_t code=effect(n.code);
                ensure(code&&graph.count<graph.order.size(),"Unknown or excess effect "+n.op);
                graph.order[graph.count++]=code;
                n.type="post";
            }
        }
        ensure(valid,"Connection type mismatch at "+n.id);
        n.state=2;
        if(summary)summary->push_back(n.op=="filter"?n.kernel+"@"+n.id:n.op);
    };
    for(const auto& n:nodes)visit(lookup.at(n.id));
    for(const auto& [id,n]:lookup){
        if(n.op=="surface"||n.op=="filter")ensure(n.uses>0,"Unused graph node "+id);
        else{
            auto uses=n.op=="skin"?1u+unsigned(graph.shadows):n.op=="display"||n.op=="capture"?0u:1u;
            ensure(n.uses==uses,"Disconnected or shared fused effect "+id);
        }
    }
    graph.filters=schedule(values,display,capture);
    return graph;
}
} // namespace

bool RasterAlgorithm::equivalent(const RasterAlgorithm& other)const{
    return shadows==other.shadows&&count==other.count&&order==other.order&&
           (filters==other.filters||(filters&&other.filters&&*filters==*other.filters));
}

void GraphPlan::checkAlgorithms()const{
    if(!algorithms){
        if(outputs)for(const auto& p:outputs->pipelines)
            ensure(!p.nodes,"Pipeline nodes require an admitted algorithm");
        return;
    }
    auto& original=algorithms->source;
    ensure(outputs&&original&&outputs->pipelines.size()==original->pipelines.size()&&
           outputs->pipelines.size()==algorithms->local.size(),"Pipeline algorithm count mismatch");
    if(outputs!=original)for(size_t i=0;i<outputs->pipelines.size();++i)
        ensure(outputs->pipelines[i].nodes==original->pipelines[i].nodes,
               "Pipeline nodes changed after admission");
}

GraphPlan compileGraph(std::span<const wire::GraphNode> nodes,const ShaderInterface& shader,
                       std::optional<wire::OutputPlan> outputs){
    const auto& filters=shader.signatures();
    checkFilters(filters);
    GraphPlan graph;
    static_cast<RasterAlgorithm&>(graph)=compileAlgorithm(nodes,filters,&graph.nodes);
    if(!outputs)return graph;
    graph.outputs=std::make_shared<const wire::OutputPlan>(std::move(*outputs));
    auto& pipelines=graph.outputs->pipelines;
    std::shared_ptr<PipelineAlgorithms> algorithms;
    for(size_t i=0;i<pipelines.size();++i){
        auto& pipeline=pipelines[i];
        if(!pipeline.nodes)continue;
        if(!algorithms){
            algorithms=std::make_shared<PipelineAlgorithms>();
            algorithms->source=graph.outputs;
            algorithms->local.resize(pipelines.size());
        }
        try{
            algorithms->local[i]=compileAlgorithm(*pipeline.nodes,filters);
        }catch(const std::runtime_error& e){
            throw std::runtime_error("Pipeline "+pipeline.name+": "+e.what());
        }
    }
    graph.algorithms=std::move(algorithms);
    return graph;
}
} // namespace studio
