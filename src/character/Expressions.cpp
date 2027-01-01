#include "Internal.hpp"
#include "core/Document.hpp"

namespace studio {
using namespace rig;

void CharacterBuilder::prepareMorphs() {
    importedMorphs=morphNames.size();
    if(!expressionProfile.empty()) loadExpressions();
    if(morphNames.empty())return;
    check(shapeEntries.size()<=12'000'000,"excessive morph data");
    morphRanges.resize(vertices.size(),glm::uvec2(0));
    for(const auto& entry:shapeEntries)++morphRanges[entry.vertex].y;
    uint32_t count=0;
    for(auto& range:morphRanges) {
        range.x=count;
        count+=range.y;
        range.y=0;
    }
    deltas.resize(count);
    for(const auto& entry:shapeEntries) {
        auto& range=morphRanges[entry.vertex];
        deltas[range.x+range.y++]={entry.position,entry.normal};
    }
    std::vector<ShapeEntry>().swap(shapeEntries);
}
namespace {
using Json=nlohmann::json;
enum class Shape {
    BlinkRight,BlinkLeft,LookX,LookY,BrowRight,BrowLeft,BrowPinch,Cheeks,
    SmileRight,SmileLeft,Jaw,Pucker,Wide,Press,UpperLip,LowerLip,Count
};
constexpr std::array<const char*,size_t(Shape::Count)> labels{
    "eyeBlinkRight","eyeBlinkLeft","eyeLookX","eyeLookY","browRaiseRight","browRaiseLeft",
    "browPinch","cheekLift","mouthSmileRight","mouthSmileLeft","jawOpen","mouthPucker",
    "mouthWide","mouthClose","mouthUpperUp","mouthLowerDown"
};
vec3 landmark(const Json& item) {
    check(item.is_array()&&item.size()==3,"invalid face landmark");
    vec3 p{item[0].get<float>(),item[1].get<float>(),item[2].get<float>()};
    check(finite(p)&&glm::length(p)<10,"invalid face landmark");
    return p;
}
float span(float value,float core,float edge) {
    return 1-glm::smoothstep(core,edge,std::abs(value));
}
float lengthParameter(const Json& data,const char* key,float lo,float hi) {
    float f=data.at(key).get<float>();
    check(f>=lo&&f<=hi,"invalid face profile dimension");
    return f;
}
struct Face {
    std::array<vec3,2> eyes;
    vec3 mouth;
    float eyeRadius,lid,brow,halfWidth,crease;
    explicit Face(const Json& data):
        eyes{landmark(data.at("rightEye")),landmark(data.at("leftEye"))},
        mouth(landmark(data.at("mouth"))),
        eyeRadius(lengthParameter(data,"eyeHalfWidth",.008f,.030f)),
        lid(lengthParameter(data,"lidHeight",.002f,.014f)),
        brow(lengthParameter(data,"browHeight",.010f,.05f)),
        halfWidth(lengthParameter(data,"mouthHalfWidth",.012f,.055f)),
        crease(lengthParameter(data,"mouthCornerLift",-.01f,.01f)) {
        check(eyes[1].x-eyes[0].x>.025f&&eyes[0].y>mouth.y+.025f&&eyes[1].y>mouth.y+.025f,
              "face landmarks out of order");
    }

    // Return a displacement in calibrated metres, plus material occlusion.
    vec4 move(Shape key,vec3 p) const {
        if(key<=Shape::Cheeks) {
            const bool left=key==Shape::BlinkLeft||key==Shape::BrowLeft||
                ((key==Shape::LookX||key==Shape::LookY||key==Shape::BrowPinch||key==Shape::Cheeks)&&
                 p.x>.5f*(eyes[0].x+eyes[1].x));
            const float side=left?1.f:-1.f;
            const vec3 d=p-eyes[left];
            const float depth=span(d.z,.014f,.035f);
            if(depth<=0)return {};
            const float x=d.x/eyeRadius;
            const float y=d.y/lid;
            if(key==Shape::BlinkLeft||key==Shape::BlinkRight) {
                // Converge the upper and lower lid toward a slightly curved
                // lash line. Keep a thin strip of surface for closed eyes.
                const float upper=std::max(1.45f,std::min(2.8f,.635f*brow/lid));
                const float coverage=depth*span(x,.87f,1.48f)*span(y,1.12f,y>0?upper:2.85f);
                const float seam=lid*(-.33f+.32f*x*x);
                const float lash=.91f*span(x,.79f,1.12f)*span(y,.94f,1.25f);
                return vec4(0,(seam-d.y)*.965f,.00052f*span(y,.5f,1.6f),lash)*coverage;
            }
            if(key==Shape::LookX||key==Shape::LookY) {
                const float mask=span(x,.29f,1.03f)*span(y,.28f,1.27f)*depth;
                return (key==Shape::LookX?vec4(.0043f,0,0,0):vec4(0,.0027f,0,0))*mask;
            }
            if(key==Shape::BrowPinch)
                return vec4(-side*.0038f,-.0042f,0,0)*span(x+.67f*side,.40f,1.3f)*span(d.y-brow,.005f,.018f)*depth;
            if(key==Shape::Cheeks)
                return vec4(0,.0035f,.0024f,0)*span(d.x-side*.012f,.01f,.031f)*span(d.y+.021f,.007f,.021f)*depth;
            return vec4(0,.007f,.0007f,0)*span(x,.93f,1.85f)*span(d.y-brow,.007f,.0175f)*depth;
        }

        const vec3 d=p-mouth;
        const float depth=span(d.z,.027f,.067f);
        if(depth<=0)return {};
        const float x=d.x/halfWidth;
        const float y=d.y-crease*x*x;
        const float corners=span(x,.32f,1.26f);
        const float lip=span(y,.006f,.018f);
        switch(key) {
        case Shape::SmileRight:case Shape::SmileLeft:{
            const float sign=key==Shape::SmileRight?-1.f:1.f;
            float mask=span(x*sign-.88f,.16f,1.18f)*span(y,.008f,.026f)*depth;
            return vec4(sign*.0048f,.0062f,-.002f,0)*mask;
        }
        case Shape::Jaw:{
            const float lower=1-glm::smoothstep(-.0028f,.0015f,y);
            const float jaw=lower*span(d.y,.043f,.077f)*span(x,.40f,1.9f);
            const float line=span(y,.00035f,.0036f)*span(x,.25f,.98f);
            return vec4(0,-.0120f*jaw,-.004f*jaw-.0040f*line,1.63f*line)*depth;
        }
        case Shape::Pucker:
            return vec4(-.27f*d.x,.10f*y,.0066f,0)*lip*corners*depth;
        case Shape::Wide:
            return vec4(.23f*d.x,-.12f*y,-.001f,0)*lip*span(x,.65f,1.52f)*depth;
        case Shape::Press:
            return vec4(0,-.48f*y,.0012f,0)*lip*corners*depth;
        case Shape::UpperLip:
            return vec4(0,.0047f,.0011f,0)*glm::smoothstep(-.001f,.004f,y)*lip*corners*depth;
        case Shape::LowerLip:
            return vec4(0,-.0048f,.0012f,0)*(1-glm::smoothstep(-.004f,.001f,y))*lip*corners*depth;
        default:return {};
        }
    }
};
} // namespace

void CharacterBuilder::loadExpressions() {
    const auto source=inputs.read(expressionProfile,65535);
    const auto data=core::Document::parse(source);
    check(data.is_object()&&data.at("format")=="studio-face"&&data.at("version")==1,"unknown face profile");
    if(data.contains("vertexCount"))check(data.at("vertexCount")==vertices.size(),"face profile topology mismatch");
    const Face face(data);
    const float reference=lengthParameter(data,"referenceHeight",.1f,10.f);
    const mat3 toCanonical=glm::mat3_cast(glm::angleAxis(facing,Y))*(reference/nativeHeight);
    gaze.bindEyes=anchor+glm::inverse(toCanonical)*(.5f*(face.eyes[0]+face.eyes[1]));
    gaze.calibrated=true;
    std::array<int,labels.size()> target{};
    std::array<int,labels.size()> matches{};
    for(size_t k=0;k<labels.size();++k) {
        target[k]=none;
        std::string label=labels[k];
        if(data.contains("aliases")&&data.at("aliases").contains(label))
            label=data.at("aliases").at(label).get<std::string>();
        check(!label.empty()&&label.size()<256,"invalid profile expression name");
        if(std::find(morphNames.begin(),morphNames.end(),label)!=morphNames.end())continue;
        target[k]=int(morphNames.size());
        morphNames.push_back(label);
        restWeights.push_back(0);
    }
    gaze.channel[0]=target[size_t(Shape::LookX)];
    gaze.channel[1]=target[size_t(Shape::LookY)];
    for(uint32_t i=0;i<vertices.size();++i) {
        const auto& v=vertices[i];
        mat4 bind(0);
        for(int k=0;k<4;++k)if(v.weights[k]>0)bind+=palette[v.joints[k]]*v.weights[k];
        vec3 p=toCanonical*(vec3(bind*v.position)-anchor);
        if(p.y<face.mouth.y-.08f||p.y>std::max(face.eyes[0].y,face.eyes[1].y)+face.brow+.022f||
           std::abs(p.x-face.mouth.x)>.116f||p.z<face.mouth.z-.085f)continue;
        const mat3 map=toCanonical*mat3(bind);
        if(std::abs(glm::determinant(map))<1.e-14f)continue;
        const mat3 inverse=glm::inverse(map);
        const vec3 normal=unit(glm::transpose(inverse)*vec3(v.normal),Z);
        const vec3 u=perpendicular(normal),w=glm::cross(normal,u);
        for(size_t k=0;k<labels.size();++k) {
            if(target[k]==none)continue;
            auto shape=Shape(k);
            const vec4 delta=face.move(shape,p);
            if(glm::dot(delta,delta)<1.e-13f)continue;
            // Reorient the original normal using the local deformation
            // gradient. Evaluate once while loading, outside the frame loop.
            const auto derivative=[&](vec3 tangent) {
                constexpr float step=.00055f;
                auto a=face.move(shape,p+tangent*step),b=face.move(shape,p-tangent*step);
                return tangent+vec3(a-b)/(2*step);
            };
            const vec3 turned=unit(glm::cross(derivative(u),derivative(w)),normal);
            const vec3 localNormal=unit(glm::transpose(map)*turned,vec3(v.normal));
            const float normalWeight=shape==Shape::BlinkLeft||shape==Shape::BlinkRight?.44f:1.f;
            const vec3 normalDelta=(localNormal-vec3(v.normal))*normalWeight;
            check(shapeEntries.size()<12'000'000,"excessive facial target data");
            shapeEntries.push_back({i,{vec4(inverse*vec3(delta),float(target[k])),vec4(normalDelta,delta.w)}});
            ++matches[k];
        }
    }
    for(size_t k=0;k<labels.size();++k)if(target[k]!=none&&matches[k]<3)
        error("face landmark did not reach the mesh for "+morphNames[target[k]]);
}
} // namespace studio
