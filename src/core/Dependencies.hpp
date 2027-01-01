#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <queue>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace studio::core {
// Cold, declaration-stable ordering for CPU tasks, output routes and GPU
// programs. A newly unblocked earlier declaration takes precedence. GPU
// dependencies that are implicit in the serial order rely on this rule.
template<class Node>
std::vector<uint32_t> dependencyOrder(const std::vector<Node>& nodes){
    if(nodes.empty())throw std::invalid_argument("Cannot order an empty plan");
    if(nodes.size()>UINT32_MAX)throw std::length_error("Too many dependencies");
    using Id=uint32_t;
    std::vector<std::vector<Id>> children(nodes.size());
    std::vector<size_t> pending(nodes.size());
    std::vector<Id> order;
    order.reserve(nodes.size());
    std::priority_queue<Id,std::vector<Id>,std::greater<Id>> ready;
    std::unordered_set<std::string_view> names;
    for(Id id=0;id<nodes.size();++id){
        const auto& node=nodes[id];
        if(node.name.empty()||!names.insert(node.name).second)
            throw std::invalid_argument("Empty or duplicate node "+node.name);
        pending[id]=node.after.size();
        if(node.after.empty())ready.push(id);
        for(auto dep:node.after){
            if(dep>=nodes.size())throw std::invalid_argument("Node "+node.name+" has an unknown dependency");
            auto& next=children[dep];
            if(!next.empty()&&next.back()==id)
                throw std::invalid_argument("Node "+node.name+" has a duplicate dependency");
            next.push_back(id);
        }
    }
    while(!ready.empty()){
        const auto id=ready.top();
        ready.pop();
        order.push_back(id);
        for(auto child:children[id])if(!--pending[child])ready.push(child);
    }
    if(order.size()!=nodes.size()){
        auto it=std::find_if(pending.begin(),pending.end(),[](size_t n){return n!=0;});
        throw std::invalid_argument("Dependency cycle blocks "+nodes[it-pending.begin()].name);
    }
    return order;
}

class Dependencies {
    struct Node {std::string name;std::vector<uint32_t> after;};
    std::vector<Node> nodes_;
public:
    uint32_t add(std::string name){
        if(nodes_.size()>=UINT32_MAX)throw std::length_error("Too many dependencies");
        const auto index=uint32_t(nodes_.size());
        nodes_.push_back({std::move(name),{}});
        return index;
    }
    void depends(uint32_t node,uint32_t predecessor){nodes_.at(node).after.push_back(predecessor);}
    std::vector<uint32_t> order()const{return dependencyOrder(nodes_);}
};
} // namespace studio::core
