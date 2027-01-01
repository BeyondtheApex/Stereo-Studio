#pragma once
#include "Graph.hpp"

namespace studio::gpu {

// Reusable primary command buffers for a producer that records a Graph.
// Owns neither the device nor the graph's imported resources. Callers must
// associate every producer lease with the returned timeline point and retire
// their readers separately, even after this command slot becomes available.
class Commands final {
    struct State;
    std::unique_ptr<State> state;
public:
    Commands(Device&,Queue owner,uint32_t slots);
    ~Commands();
    Commands(const Commands&)=delete;
    Commands& operator=(const Commands&)=delete;
    // A committed slot stays unavailable until explicitly retired, including
    // when the queue has already completed it. Neither operation blocks.
    bool begin(uint32_t slot);
    Graph& graph();
    TimelinePoint commit(const char* source);
    // First cancel all publishers participating in an unsubmitted graph.
    void cancel();
    TimelinePoint pending(uint32_t slot)const;
    bool retire(uint32_t slot);
};
}
