#include "surface.slang"

// Only masked character parts interpolate UVs into a depth pass. Their
// transformed positions, base alpha and cutoff are shared with main color.
[shader("vertex")]
MaterialUV shadowCutoutVertex(Vertex v){
    MaterialUV o;
    o.clip=shadowVertex(v);
    o.uv=v.uv.xy;
    return o;
}
[shader("fragment")]
void shadowCutoutDepth(MaterialUV i){
    if(actorCutout(actorBase(i.uv)))discard;
}
