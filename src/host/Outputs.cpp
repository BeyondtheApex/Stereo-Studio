#include "Outputs.hpp"
#include "xr/XrHost.hpp"

namespace studio::host {
struct WindowAdapter {
    static Present& get(void* ptr){return *static_cast<Present*>(ptr);}
    static OutputChange probe(void* ptr,bool optional){
        auto& p=get(ptr);
        if(p.suspended)return {OutputChange::Unavailable};
        if(!p.dirty&&p.swap)return {};
        if(optional){
            auto status=p.pollRetirement();
            if(status==VK_TIMEOUT||status==VK_NOT_READY)return {OutputChange::Unavailable};
            checkResult(status,"Check window retirement");
        }
        if(p.surfaceLost||!p.surface)p.reopen();
        // Keep the proposed extent after a rejected optional negotiation.
        // A size/loss event invalidates it, as does committing an attempt.
        if(!optional||!p.candidate)p.candidate=p.configuration();
        if(!p.candidate)return {OutputChange::Unavailable};
        return {OutputChange::Replace,p.candidate->imageExtent,p.candidate->imageUsage,p.candidate->imageFormat};
    }
    static bool replace(void* ptr){
        auto& p=get(ptr);
        ensure(p.candidate.has_value(),"Missing window negotiation");
        auto candidate=*p.candidate;
        p.candidate.reset();
        return p.replace(candidate);
    }
    static bool acquire(void* ptr,uint32_t slot,bool optional,AcquiredOutput& out){
        auto& p=get(ptr);
        if(!p.acquireFrame(slot,optional?Present::Wait::Optional:Present::Wait::Required))return false;
        out.image=&p.images[p.imageId];
        out.ready=p.acquisition;
        out.complete=p.ready[p.imageId];
        out.waitStages=VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        out.finalLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        return true;
    }
    static bool current(void* ptr,const AcquiredOutput& out){
        auto& p=get(ptr);
        return p.acquisition==out.ready&&p.imageId<p.images.size()&&
               out.image==&p.images[p.imageId]&&out.complete==p.ready[p.imageId];
    }
    static VkResult abandon(void* ptr)noexcept{return get(ptr).abandon();}
    static void submitted(void* ptr,OutputReceipt receipt)noexcept{get(ptr).submitted(receipt.point);}
    static void present(void* ptr){get(ptr).show();}
    static VkResult finish(void* ptr,bool wait)noexcept{
        return wait?get(ptr).finishFrames():get(ptr).pollRetirement();
    }
};
OutputAdapter windowOutput(Present& p,std::string_view name,Present::Wait mode){
    static constexpr OutputOps ops{
        WindowAdapter::probe,WindowAdapter::replace,WindowAdapter::acquire,WindowAdapter::current,
        WindowAdapter::abandon,WindowAdapter::submitted,WindowAdapter::present,WindowAdapter::finish
    };
    if(!p.swap&&mode==Present::Wait::Optional)
        return {{name,wire::TargetKind::Window,{},VK_FORMAT_UNDEFINED,wire::TargetColor::Display,1,0},
                &ops,&p,true,true};
    ensure(p.swap&&!p.images.empty(),"Negotiate a drawable window before registering it");
    return {{name,wire::TargetKind::Window,p.size,p.format,wire::TargetColor::Display,1,p.images[0].usage},
            &ops,&p,mode==Present::Wait::Optional,true};
}

OutputAdapter projectionOutput(XrHost& xr,std::string_view name){
    // PRIMARY_STEREO is a property of this host. The renderer also accepts
    // other layer counts and projection orders from externally supplied views.
    static constexpr uint32_t stereo[]={0,1};
    static constexpr OutputOps ops{
        .acquire=[](void* ptr,uint32_t,bool,AcquiredOutput& out){
            auto& host=*static_cast<XrHost*>(ptr);
            auto& views=host.views();
            out.image=&host.output();
            out.projections=PredictedViews{views.vp,views.eye,views.nearPlane,views.farPlane,host.predictedTimeNs()};
            out.finalLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            return true;
        },
        .current=[](void* ptr,const AcquiredOutput& out){
            auto& host=*static_cast<XrHost*>(ptr);
            return out.image==&host.output()&&out.projections&&
                   out.projections->predictedTimeNs==host.predictedTimeNs();
        },
        .submitted=[](void* ptr,OutputReceipt receipt)noexcept{
            static_cast<XrHost*>(ptr)->submitted(receipt.point);
        }
    };
    return {{name,wire::TargetKind::XR,xr.extent(),xr.format(),wire::TargetColor::Display,
             uint32_t(std::size(stereo)),VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,stereo},&ops,&xr,false,true};
}
} // namespace studio::host
