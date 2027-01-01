[[vk::binding(0, 0)]] RWStructuredBuffer<float4> frusta;

[shader("compute")]
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    for(uint i=0;i<2;i++){
        uint j=i*6;
        frusta[j]=float4(1,0,0,i==0?.25:-.0625);
        frusta[j+1]=float4(-1,0,0,i==0?-.0625:.25);
        frusta[j+2]=float4(0,1,0,4);
        frusta[j+3]=float4(0,-1,0,4);
        frusta[j+4]=float4(0,0,1,0);
        frusta[j+5]=float4(0,0,-1,2);
    }
}
