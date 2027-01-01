#pragma once
#include <vulkan/vulkan.h>
#include <atomic>
#include <cstddef>
#include <mutex>

namespace studio::gpu {

// Last resort for a failed batch whose recovery submission also failed.
// Every admitted producer embeds one Entry. Holding a failed producer needs
// no new allocation, no queue access and no permission to reuse its storage.
class FailedSubmissions final {
public:
    class Entry {
        friend class FailedSubmissions;
        using Release=void(*)(Entry*,VkResult) noexcept;
        // A queue drain cannot discharge an external reference (e.g. WSI).
        using Confirm=VkResult(*)(Entry*) noexcept;
        VkDevice device_;
        Release release_;
        Confirm confirm_;
        Entry* next_{};
        bool held_{};
    protected:
        Entry(VkDevice device,Release release,Confirm confirm=nullptr) noexcept
            :device_(device),release_(release),confirm_(confirm){}
        ~Entry()=default;
        Entry(const Entry&)=delete;
        Entry& operator=(const Entry&)=delete;
    };

    VkResult status() const noexcept {return failure_.load(std::memory_order_acquire);}
    size_t pending() const noexcept {
        std::lock_guard lock(mutex_);
        return count_;
    }

    // A successful transfer makes the device owner solely responsible for
    // the producer. Stop admitting new producers while status() is failing.
    [[nodiscard]] bool hold(Entry& entry,VkResult failure) noexcept {
        std::lock_guard lock(mutex_);
        if(failure==VK_SUCCESS||entry.held_||!entry.device_||!entry.release_||
           (device_&&entry.device_!=device_))return false;
        // A nested release already runs against a proven batch. External
        // obligations must accompany the original handoff, before callbacks.
        if(terminal_!=VK_NOT_READY&&entry.confirm_)return false;
        device_=entry.device_;
        entry.held_=true;
        entry.next_=head_;
        head_=&entry;
        if(!count_&&terminal_==VK_NOT_READY)failure_.store(failure,std::memory_order_release);
        ++count_;
        return true;
    }

    // A retained reader can own the last reference to another producer.
    // That producer already has a terminal result for this exact device.
    VkResult retiring(VkDevice device) const noexcept {
        std::lock_guard lock(mutex_);
        return device&&device==device_?terminal_:VK_NOT_READY;
    }

    // Called after all producers stop. No queue lock or registry lock under
    // callbacks. Nested handoffs represent earlier work on the same device.
    // Keep submissions disabled until the last such handoff has retired.
    [[nodiscard]] bool retire(VkDevice device,VkResult completion,VkResult* extra=nullptr) noexcept {
        std::unique_lock lock(mutex_);
        if(confirming_||terminal_!=VK_NOT_READY)return false;
        if(!head_)return true;
        if(device!=device_||(completion!=VK_SUCCESS&&completion!=VK_ERROR_DEVICE_LOST))return false;
        // Prove ALL foreign uses before releasing even an ordinary reader.
        // The first unknown leaves the entire batch in place for a retry.
        Entry* confirmed{};
        while(completion==VK_SUCCESS&&confirmed!=head_){
            auto* first=head_;
            confirming_=true;
            lock.unlock();
            VkResult status=VK_SUCCESS;
            for(auto* e=first;e!=confirmed;e=e->next_){
                if(e->confirm_)status=e->confirm_(e);
                if(status!=VK_SUCCESS)break;
            }
            lock.lock();
            confirming_=false;
            if(status!=VK_SUCCESS){
                if(extra)*extra=status;
                if(status!=VK_ERROR_DEVICE_LOST)return false;
                completion=status;
            }
            confirmed=first;
        }
        terminal_=completion;
        while(head_){
            auto* current=head_;
            head_=nullptr;
            count_=0;
            lock.unlock();
            while(current){
                auto* next=current->next_;
                current->release_(current,completion);
                current=next;
            }
            lock.lock();
        }
        device_={};
        terminal_=VK_NOT_READY;
        failure_.store(VK_SUCCESS,std::memory_order_release);
        return true;
    }
private:
    VkDevice device_{};
    VkResult terminal_{VK_NOT_READY};
    bool confirming_{};
    mutable std::mutex mutex_;
    std::atomic<VkResult> failure_{VK_SUCCESS};
    Entry* head_{};
    size_t count_{};
};

} // namespace studio::gpu
