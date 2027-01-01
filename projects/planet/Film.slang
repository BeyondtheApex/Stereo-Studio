#include "Common.slangh"
// Both position and radius use viewport heights. Only the cap silhouette
// changes on impact. The liquid volume and motion come from the simulation.
struct Bead {float4 centre;float4 flow;};
[[vk::binding(1)]] StructuredBuffer<Bead> film;
struct Cap {
    float4 position:SV_Position;
    noperspective float2 point:TEXCOORD0;
    nointerpolation float4 shape:TEXCOORD1;
    nointerpolation float2 contact:TEXCOORD2;
};
[shader("vertex")]
Cap projectBead(uint vertex:SV_VulkanVertexID,uint instance:SV_VulkanInstanceID,uint eye:SV_ViewID){
    Bead bead=film[instance];
    Cap o;
    o.position=float4(0.,0.,2.,1.);
    o.point=0.;o.shape=0.;o.contact=0.;
    if(bead.centre.z<=0.||disabled(512)||disabled(16))return o;
    float2 velocity=bead.flow.xy;
    float speed=length(velocity);
    float seed=bead.centre.w;
    float angle=speed>.0001?atan2(velocity.y,velocity.x):PI*.5;
    float age=bead.flow.z;
    bool track=age<0.;
    float damp=track?0.:exp(-age*18.);
    float oscillation=damp*sin(age*(79.+34.*seed));
    float radius=bead.centre.z*(1.+.19*oscillation);
    float size=radius*frame[0].y;
    // For a track the flow vector reaches from the previous contact point
    // to the next. Round both ends so successive segments join smoothly.
    float stretch=track?.5*speed/radius:1.+1.68*speed/(.49+speed);
    float2 edge=float2(vertex==0||vertex==3||vertex==5?-1.:1.,vertex==0||vertex==1||vertex==3?-1.:1.);
    // Leave room for a narrow neck at the trailing contact line.
    float2 extent=track?float2(stretch+1.,1.):float2(1.43*stretch,1.41);
    float2 v=edge*extent+edge*1.25/max(.25,size);
    float2 centre=bead.centre.xy-float2(.14*eyeOffset(eye),0.);
    float2 p=centre+radius*rotate2(v,angle);
    o.position=float4(2.*p*float2(frame[0].y/frame[0].x,1.),.5,1.);
    o.point=v;
    o.shape=float4(size,stretch,seed*2.*PI,bead.flow.w);
    o.contact=float2(oscillation,track?-1.:damp);
    return o;
}
[shader("fragment")]
float4 depositWater(Cap cap):SV_Target0 {
    float size=cap.shape.x,stretch=cap.shape.y,seed=cap.shape.z;
    float2 q=cap.point;
    if(cap.contact.y<0.){
        q.x-=clamp(q.x,-stretch,stretch);
        float d=length(q);
        float aa=.86/max(size,.5);
        float coverage=ramp(1.+aa,1.-aa,d);
        float wet=cap.shape.w;
        float height=size*wet*max(0.,1.-d*d);
        return float4(height,1.,wet,size)*coverage;
    }
    float trailing=ramp(.28,-.84,q.x);
    float motion=(stretch-1.)*.59;
    q.x/=lerp(1.+.14*motion,stretch,trailing);
    q.y+=.096*motion*trailing*sin(3.*q.x+seed);
    q.y*=1.+motion*(.21+1.14*trailing);
    float a=atan2(q.y,q.x+.00001);
    // Contact-angle hysteresis pins an uneven edge to the glass. The
    // oscillating lobes decay quickly as a fresh splat relaxes.
    float radius=1.+(.086+.085*cap.contact.x)*sin(2.*a+seed)+
                 .051*cos(3.*a-seed*2.)+.022*sin(5.*a+seed)+
                 cap.contact.y*.068*cos(8.*a+seed);
    float d=length(q)/radius;
    float aa=.92/max(.5,size);
    float mask=ramp(1.+aa,1.-aa,d)*ramp(.06,.99,size);
    float height=max(0.,sqrt(max(0.,1.-.87*d*d))-.360555);
    float wet=cap.shape.w;
    height*=size*wet*(1.-.19*cap.contact.x)*(1.-.46*trailing*motion);
    return float4(height*mask,mask,mask*wet,mask*size);
}
