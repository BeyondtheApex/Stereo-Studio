#pragma once
#include "Executor.hpp"
#include <TaskScheduler.h>

namespace studio::jobs {

class Enki final : public Executor {
    enki::TaskScheduler scheduler;
    uint32_t count_;
    struct Pending final:enki::ITaskSet {
        Background work;
        explicit Pending(Background&& item):work(std::move(item)) {
            m_Priority=enki::TaskPriority(enki::TASK_PRIORITY_NUM-1);
        }
        void ExecuteRange(enki::TaskSetPartition,uint32_t) override {auto run=std::move(work.run);run();}
    };
    std::vector<std::unique_ptr<Pending>> pending;
    struct Batch final : enki::ITaskSet {
        Run*& current;
        Id id;
        Batch(Run*& run,Id i):current(run),id(i){}
        void ExecuteRange(enki::TaskSetPartition p,uint32_t worker) override {
            current->execute(id,p.start,p.end,worker);
        }
    };
    struct Owner final : enki::IPinnedTask {
        Run*& current;
        Id id;
        Owner(Run*& run,Id i):IPinnedTask(0),current(run),id(i){}
        void Execute() override {
            current->execute(id,0,current->call(id).size(),0);
        }
    };
    struct Schedule final : Cache {
        Run* current{};
        std::vector<std::unique_ptr<enki::ICompletable>> nodes;
        std::vector<Id> roots;
        enki::ICompletable done;
        // Dependency destructors unlink from both ends. Destroy them first.
        std::unique_ptr<enki::Dependency[]> edges;

        explicit Schedule(const Plan& plan) {
            auto spec=plan.nodes();
            std::vector<bool> leaf(spec.size(),true);
            size_t count=0;
            nodes.reserve(spec.size());
            for(Id i=0;i<spec.size();++i) {
                const auto& node=spec[i];
                if(node.affinity==Affinity::Owner)nodes.push_back(std::make_unique<Owner>(current,i));
                else nodes.push_back(std::make_unique<Batch>(current,i));
                if(node.after.empty())roots.push_back(i);
                for(auto parent:node.after)leaf[parent]=false;
                count+=node.after.size();
            }
            count+=std::count(leaf.begin(),leaf.end(),true);
            edges=std::make_unique<enki::Dependency[]>(count);
            size_t cursor=0;
            for(Id i=0;i<spec.size();++i) {
                for(auto parent:spec[i].after)
                    nodes[i]->SetDependency(edges[cursor++],nodes[parent].get());
                if(leaf[i])done.SetDependency(edges[cursor++],nodes[i].get());
            }
        }
        void submit(enki::TaskScheduler& scheduler,Run& run) {
            current=&run;
            auto spec=run.plan().nodes();
            // A root can complete inside AddTaskSetToPipe, so rebind all
            // downstream partitions before making any node runnable.
            for(Id i=0;i<spec.size();++i)if(spec[i].affinity==Affinity::Any) {
                auto& batch=static_cast<Batch&>(*nodes[i]);
                batch.m_SetSize=run.call(i).size();
                batch.m_MinRange=run.call(i).minRange();
            }
            for(auto id:roots) {
                if(spec[id].affinity==Affinity::Owner)scheduler.AddPinnedTask(static_cast<Owner*>(nodes[id].get()));
                else scheduler.AddTaskSetToPipe(static_cast<Batch*>(nodes[id].get()));
            }
            scheduler.WaitforTask(&done,enki::TASK_PRIORITY_HIGH);
            current=nullptr;
        }
    };
public:
    explicit Enki(uint32_t workers):count_(workers) {
        if(!workers||workers==std::numeric_limits<uint32_t>::max())
            throw std::invalid_argument("Invalid enkiTS worker count");
        scheduler.Initialize(workers+1);
    }
    ~Enki() override {
        for(auto& task:pending)if(!task->GetIsComplete())task->work.stop.request_stop();
        scheduler.WaitforAllAndShutdown();
    }
    bool room() override {
        std::erase_if(pending,[](const auto& task){return task->GetIsComplete();});
        // Leave at least one worker for foreground work when possible.
        return pending.size()<std::max(1u,count_-1);
    }
    void submit(Background&& work) override {
        auto& next=pending.emplace_back(std::make_unique<Pending>(std::move(work)));
        scheduler.AddTaskSetToPipe(next.get());
    }
    uint32_t workers() const noexcept override {return count_;}
    std::string_view name() const noexcept override {return "enkiTS";}
    void dispatch(Run& run) override {
        auto& cache=run.cache();
        if(!dynamic_cast<Schedule*>(cache.get()))cache=std::make_unique<Schedule>(run.plan());
        static_cast<Schedule&>(*cache).submit(scheduler,run);
    }
};
} // namespace studio::jobs
