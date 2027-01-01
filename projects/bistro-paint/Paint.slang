// Continuous painted light. Every pixel uses the same transfer, with no colour keys,
// camera presets, per-material palettes or reference images bound to the GPU.
#include "Daylight.slangh"

struct Eye { uint eye; uint lightCount; };
[[vk::push_constant]] ConstantBuffer<Eye> params;
[[vk::binding(0)]] StructuredBuffer<float4> frame;
[[vk::binding(1)]] Texture2D<float4> surface;
[[vk::binding(2)]] Texture2D<float4> albedo;
[[vk::binding(3)]] Texture2D<float4> reflectance;
[[vk::binding(4)]] Texture2D<float4> radiance;
[[vk::binding(5)]] Texture2D<float4> direct;
[[vk::binding(6)]] Texture2D<float> glassZ;
[[vk::binding(7)]] Texture2D<float> sceneZ;
[[vk::binding(8)]] Texture2D<float3> emit;
[[vk::binding(9)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> painted;

[[vk::binding(12)]] Texture2D<float4> pigment;
[[vk::binding(13)]] Texture2D<float4> detailNormal;

[[vk::binding(14)]] Texture2D<float4> glaze;
[[vk::binding(15)]] StructuredBuffer<float4> localLights;
[[vk::binding(16)]] Texture2D<float4> opaqueRadiance;

float3 octNormal(float2 packed) {
    float2 xy=2*packed-1;
    float3 n=float3(xy,1-abs(xy.x)-abs(xy.y));
    n.xy-=sign(xy)*saturate(-n.z);
    return normalize(n);
}

float Y(float3 rgb) { return dot(rgb, float3(.2126, .7152, .0722)); }
float maxC(float3 c) { return max(c.r, max(c.g,c.b)); }
float minC(float3 c) { return min(c.r, min(c.g,c.b)); }
float3 chroma(float3 c) {
    float3 v = sqrt(max(0,c));
    return (v - Y(v)) / max(.024, Y(v));
}
float3 limitGamut(float value, float3 tint) {
    float scale = max(maxC(tint)/max(.001,1-value), -minC(tint)/max(.001,value));
    return value + tint / max(1.0,scale);
}

#include "Planes.slangh"

// Pigment strength is continuous in saturation and illumination. Recombine
// chroma about a fixed luminance, compressing all channels by the same factor
// when the result would leave the display gamut.
float3 mixPigment(float value, float3 bodyChroma, float3 light, float3 lightTint,
                  float purity, float chromatic, float outdoor, float keyStrength,
                  float gloss, float up, float sunlit, float thin) {
    float inside=1-outdoor;
    // Keep a greater share of the local pigment in daylight, allowing the
    // colour of the key light into warm half-tones without tinting the blacks.
    float3 reflected=chroma(light);
    float keyMix=inside*max(keyStrength,.61*up)*smoothstep(.09,.42,value)*(1-.68*gloss);
    float3 local=lerp(bodyChroma,reflected,saturate(.089+.48*keyMix+.63*gloss));
    float richness=1.15-.33*smoothstep(.20,1.29,purity);
    richness*=1-.23*outdoor*smoothstep(.30,.70,value)+.30*thin;
    richness+=.10*inside*chromatic;
    richness*=1-.21*smoothstep(.64,.82,value);
    richness*=1-.52*smoothstep(.61,.96,value)*(1-chromatic);
    float3 color=local*richness*value;
    float shade=smoothstep(.038,.40,value)*(1-smoothstep(.42,.91,value));
    float3 wash=lerp(float3(-.042,.006,.033),float3(-.075,.010,.101),outdoor);
    wash*=shade*(.9+.10*outdoor)*lerp(1.0,.15,keyMix)*(1-.86*sunlit);
    wash*=1-.62*chromatic+.22*thin;
    wash+=float3(-.022,.003,.021)*inside*(1-keyMix)*shade;
    wash+=sunlit*float3(-.011,.001,.020)*(.25+.75*outdoor)*(1-chromatic);
    wash+=outdoor*(.73+.27*sunlit)*float3(.028,.011,-.025)*smoothstep(.06,.28,purity)*(1-.72*chromatic);
    wash+=thin*float3(.048,.038,-.049)*smoothstep(.22,.72,value);
    wash+=keyMix*.27*clamp(lightTint,-.38,.38)*(1-.67*smoothstep(.69,.95,value));
    color+=wash-Y(wash);
    float strength=length(color);
    color*=1+(.04+.12*inside)*(1-smoothstep(.075,.21,strength))-.20*inside*smoothstep(.21,.37,strength);
    return limitGamut(value,color);
}

// Use a common soft shoulder for the measured RGB return. One scale for
// all channels preserves the spectrum of a lamp in the darker half-tones.
float3 transportResponse(float3 rgb) {
    float3 e=max(0.,rgb)*frame[3].w;
    float y=Y(e);
    float toe=.76+.24*smoothstep(.0,.072,y);
    return sqrt(e*(toe/(1+y)));
}

#ifdef BISTRO_NIGHT
#include "night/Light.slangh"
#endif
#include "Reflections.slangh"

// The broad lamp estimate has no visibility test of its own. Compare it
// with the filtered return at the receiver before letting it fill shadows.
float3 shelteredResponse(float3 traced, float3 fill, float total, float directEnergy,
                         float albedoY, float diffuse, float recess, out float weight) {
    // A noisy indirect sample in a recess must not drive the gain on its
    // own. Only the gain uses this bound. Keep the entire traced return.
    float signal=min(total,.25*total+1.68*directEnergy);
    float support=signal/(signal+.34*Y(fill)+.0002);
    float exposure=smoothstep(.010,.067,signal/max(.008,albedoY));
    float lit=exposure*smoothstep(.34,.69,support)*(1-.65*recess);
    // Separate illuminated planes from recesses using incident light per
    // unit reflectance. Roll off the extra gain toward bright reflections.
    float gain=1.29*lit*rsqrt(1+116*total)-.26*(1-exposure);
    float3 received=traced*(1+diffuse*gain)+.12*fill*lerp(1.,support,diffuse);
    float3 rgb=transportResponse(received*(1-.20*recess));
    weight=.81-.21*smoothstep(.023,.14,total)+.105*diffuse*(1-lit);

    // Preserve the hue of the returned light. Recover muted half-tones
    // around constant luma, easing off before a channel reaches black.
    float y=Y(rgb);
    float muted=1-smoothstep(.04,.25,maxC(rgb)-minC(rgb));
    float strength=diffuse*(.13+.36*muted)*(1-smoothstep(.30,.65,y));
    float headroom=.85*minC(rgb)/max(.0001,y-minC(rgb));
    return rgb+(rgb-y)*min(strength,headroom);
}

[shader("compute")]
[numthreads(8,8,1)]
void paintLight(uint3 tid : SV_DispatchThreadID) {
    int2 p=tid.xy, hi=int2(frame[0].xy)-1;
    if(any(p>hi)) return;
    float4 face=surface[p];
    float4 key=direct[p];
    float3 base=albedo[p].rgb;
    float4 f0=reflectance[p];
    float3 incident=radiance[p].rgb;
    bool through=glassZ[p]<sceneZ[p];
    // Unobstructed sky already has its physical colour in radiance.
    // Do not pass it through a material with zero normal and reflectance.
    if (sceneZ[p]>=1.0 && !through) {
        float3 skyColor=max(0.,incident)*frame[3].w/4.8;
#ifdef BISTRO_NIGHT
        skyColor*=1.65;
#endif
        painted[p]=float4(skyColor/(1+.18*Y(skyColor)),1);
        return;
    }
    float3 N=dot(face.xyz,face.xyz)>.25?face.xyz:octNormal(detailNormal[p].xy);
    uint cam=6+8*params.eye;
    float2 st=((float2(p)+.5+frame[2].xy)*frame[0].zw*2-1)*frame[1].zw;
    float3 ray=frame[cam+3].xyz+st.x*frame[cam+1].xyz-st.y*frame[cam+2].xyz;
    Stroke s=planes(p,hi,face,key.w,base,incident,ray);
    float3 V=-normalize(ray);
    if(dot(V,N)<0) N=-N;
    float grazing=1-saturate(dot(N,V));
    float metal=smoothstep(.04,.26,maxC(f0.rgb));
    float4 broad=pigment[p];
    float thin=broad.a*(1-smoothstep(.018,.095,maxC(f0.rgb)));
    float roughness=detailNormal[p].z;
    float polish=smoothstep(.003,.13,maxC(f0.rgb))*(1-smoothstep(.48,.9,roughness));
    float gloss=lerp(metal,1.0,through?.82:0.0);
    float3 light=lerp(s.light,incident,.14+.48*gloss);
    float3 body=lerp(s.body,base,.21+.61*gloss);
    float smoothing=(.84-.38*metal)*(through?.24:1.)*(1-thin)*smoothstep(.0,.018,Y(body));
    float recess;
    float3 meanDirect;
    light=soften(p,hi,face,key,body,light,smoothing,ray,N,recess,meanDirect);
    // Calm fine surface noise, keeping the original contrast at seams, type and decoration.
    float3 delta=(broad.rgb-body)/(body+.008);
    float amount=(1-smoothstep(.14,.52,maxC(abs(delta))))*(1-gloss)*(1-thin)*.61;
    float3 reduction=1+amount*delta;
    body*=reduction;
    light*=reduction;
    float reflectY=Y(body);
    // A dark diffuse base does not imply intense diffuse illumination.
    // Estimate how much returned energy can come from the reflective lobe.
    float specY=Y(f0.rgb);
    float reflectedShare=specY/(.024+specY+reflectY*1.9);
    float specWeight=saturate(reflectedShare*(.52+.48*polish)+.15*metal);
    float total=Y(light);
    float directY=Y(key.rgb*reduction);
    float diffuseScale=reflectY+.10*specY;
    float lambert=total/max(.008,diffuseScale);
    float sunlit=smoothstep(.20,1.1,directY/max(.014,diffuseScale));
    float luminous=smoothstep(.045,.64,Y(emit[p]));
    // Colour constancy follows the energy arriving at the surface. It has
    // no preference for a particular hue of light or paint.
    float nearZ=frame[1].x, farZ=frame[1].y;
    float z=nearZ*farZ / (farZ-sceneZ[p]*(farZ-nearZ));
    float3 position=frame[cam].xyz+ray*z;
    float4 probe=daylightAt(position+N*.38+float3(0,.21,0));
    float energy=probe.x;
    float outdoor=smoothstep(.002,.065,energy);
    // Exposure adapts to the sky at the eye. Only a change of illumination
    // between the viewer and a receiver calls for extra interior contrast.
#ifdef BISTRO_NIGHT
    float eyeSky=frame[6+8*uint(frame[3].y)].x;
    float adaptation=0;
#else
    float eyeSky=smoothstep(.001,.080,daylightAt(frame[cam].xyz).x);
    float adaptation=eyeSky*(1-smoothstep(.0004,.013,energy));
#endif
    float up=saturate(N.y);
    float facing=saturate(dot(N,frame[4].xyz));
    float3 perturbed=octNormal(detailNormal[p].xy);
    float3 R=reflect(-V,normalize(N+perturbed*.24));

    // An open sky gives the unlit side of a plane a cooler, broader response.
    // Keep the contour of the incoming light and retain contact at deep occlusion.
    float ambient=sqrt(outdoor)*(1-sunlit)*(1-.982*up)*smoothstep(.001,.075,lambert);
    float lift=ambient*(.099+.158*facing);
    float3 bodyChroma=chroma(body);
    float purity=maxC(bodyChroma)-minC(bodyChroma);
    float chromatic=smoothstep(.13,1.22,purity);
    float scattering = thin*sqrt(outdoor)*(.061+.54*up+.33*facing)*smoothstep(.010,.19,lambert);
    // Large source approximation for the diffuse return only. Preserve
    // occlusion by conditioning the fill on the visible incident light.
    float contact=lambert/(.042+lambert);
    float3 bounce=probe.yzw/(1+.033*Y(probe.yzw));
    float inside=1-outdoor;
    // Visibility of the upper hemisphere, independent of camera placement.
    // A covered entrance is a continuous transition to the daylight model.
    float shelter=1-smoothstep(.00065,.026,energy);
    float wrap=saturate(.62+.38*N.y+.26*dot(N,frame[4].xyz));
    // The broad footprint belongs to a receiver. Local energy has to
    // fall off into recesses instead of putting a grey floor under them.
    float diffuseReturn=(.07+.93*contact)*(1-.62*recess);
    float proximity=smoothstep(4.,21.,Y(probe.yzw));
    float3 warmth=lerp(1.,float3(1.19,1.01,.73),.55+.45*proximity);
    float3 roomLight=bounce*warmth*(.005+.0085*proximity+.005*up)+float3(.029,.025,.024);
    float3 skyReturn=float3(.073,.087,.11)*(.55+.45*facing)*(1-sunlit)*(1-.80*up);
    float3 fill=lerp(roomLight*(wrap+.61*up),skyReturn,outdoor);
    // Indirect daylight rolls onto receiving planes in partial enclosure.
    // Keep the horizon cool, letting a warm source reach upward-facing planes.
    float opening=sqrt(saturate(energy/.018))*(1-outdoor);
    fill+=opening*float3(.15,.16,.18)*(.25+.75*wrap);
    fill+=inside*up*up*float3(.119,.079,.037)*saturate(.21*Y(bounce));
    // Broad, side-facing receivers pick up the local light with a soft
    // angular falloff. Retain the darker unlit side and the contact shadow.
    fill+=inside*proximity*wrap*(1-abs(N.y))*float3(.085,.057,.028);
    float3 softSource=probe.yzw/max(.001,maxC(probe.yzw));
    float poolWeight=adaptation*up*up*smoothstep(1.5,8.,Y(probe.yzw));
    fill+=softSource*poolWeight*.105;
    float3 softBounce=fill*diffuseReturn*body*(1-.75*gloss);
    float3 tracedLight=light;
    light+=softBounce;
    // Smooth surfaces reflect a broad source even when the pigment is
    // black. Retain a cooler lower hemisphere opposite the warm key.
    float3 pool=lerp(float3(.49,.72,.94),float3(1,.83,.60),smoothstep(-.65,.43,R.y));
    float reflectedFill=(.002+.014*saturate(Y(bounce)*.092))*(.19+.81*contact);
    light+=pool*f0.rgb*inside*reflectedFill*(.60+.76*polish);
    float3 illumination=(light+.00025)/(body+.006);
    float3 lightTint=chroma(illumination);
    float keyStrength=smoothstep(.04,.46,Y(light)/max(.008,diffuseScale));
    float3 source=light+body*(lift+scattering);
    float x=Y(source)*frame[3].w/4.8;
    x*=1-.23*recess;
    x *= 1+.25*chromatic*(1-sunlit)+.68*metal+.062*keyStrength;
    x *= 1+outdoor*(.42*chromatic+.32*sunlit)*(1-smoothstep(.013,.059,reflectY));
    // Narrow the diffuse range on sun-facing pigment. Preserve specular
    // variation and cool, open half-tones under partial occlusion.
    x *= 1-.165*outdoor*sunlit*(1-gloss)*smoothstep(.021,.091,x)*(1-smoothstep(.11,.31,reflectY));
    x *= 1-.17*metal*smoothstep(.064,.23,x);
    float darkInk=(1-outdoor)*(1-smoothstep(.004,.028,x));
    x *= 1-.215*darkInk;
    float cavity = smoothstep(.009,.16,lambert);
    x*=1+inside*(.32*smoothstep(.18,.53,lambert)+.79*up-.19)*cavity*(1-.94*specWeight);
    x+=.003*polish*up*cavity;
    float darkFinish=polish*(1.-smoothstep(.006,.029,reflectY));
    x+=.003*inside*darkFinish*cavity*lerp(.24,1.,metal);
    x*=1+.62*inside*(maxC(f0.rgb)-minC(f0.rgb));
    // Retain narrow bright glints while giving broad reflections a longer shoulder.
    x/=1+inside*specWeight*(.26+.51*roughness)*smoothstep(.024,.135,x);
    // The strongest keys and the very bottom of the toe retain detail.
    // A dim enclosure seen from daylight loses diffuse exposure first.
    float halfTone=smoothstep(.0005,.009,x)*(1-smoothstep(.034,.119,x));
    float litPlane=up*up*(.55+.45*contact);
    x*=1-adaptation*halfTone*(.50-.39*litPlane)*(1-.47*specWeight);
    // A continuous shoulder with a narrow toe keeps the deepest creases dark.
    float density=lerp(4.20,7.90-.86*inside,smoothstep(.024,.128,x));
    float value=.021+.942*sqrt(saturate(1-exp(-density*x)));
    value+=(.014+.014*inside)*(1-smoothstep(.002,.017,x))*smoothstep(.00001,.0022,x);
    value+=.053*inside*(1-specWeight)*smoothstep(.43,.72,value)*(1-smoothstep(.77,.94,value));
    value+=.022*smoothstep(.012,.17,reflectY)*(1-smoothstep(.025,.075,x));
    value+=.056*smoothstep(.12,.26,reflectY)*smoothstep(.014,.06,x)*(1-smoothstep(.079,.18,x));
    value+=.030*chromatic*(1-smoothstep(.019,.09,x));
    value+=.057*chromatic*outdoor*smoothstep(.08,.29,lambert)*(1-smoothstep(.30,.75,lambert));
    // Keep surface colour readable in hard sunlight even on a strongly
    // pigmented dielectric. Use saturation and diffuse energy, never hue.
    value-=(.028+.035*chromatic)*chromatic*smoothstep(.20,.56,value)*outdoor;
    value-=.044*smoothstep(.97,1.72,purity)*smoothstep(.14,.41,value)*(1-gloss)*outdoor;
    value-=.037*sunlit*exp(-8*reflectY)*smoothstep(.50,.66,value);
    value-=.046*metal*(1-smoothstep(.04,.15,reflectY))*smoothstep(.26,.62,value);
    value+=.049*outdoor*smoothstep(.06,.20,purity)*(1-smoothstep(.28,.68,purity))
                *smoothstep(.13,.34,value)*(1-smoothstep(.50,.70,value));
    value+=.048*smoothstep(.06,.22,lambert)*(1-smoothstep(.05,.15,x))*outdoor*(1-up);
    // Give dark reflective occluders a clear silhouette against lit surfaces.
    value-=.049*outdoor*(1-smoothstep(.012,.042,reflectY))*(1-smoothstep(.09,.21,x))*(1-chromatic);
    value+=.011*inside*(1-smoothstep(.002,.007,x));
    value+=.015*gloss*inside*(1-smoothstep(.008,.12,x));
    value+=.022*smoothstep(.19,.8,x);
    float shape=dot(N,normalize(float3(-.41,.80,-.43)));
    value*=1+(.135*shape+(.035+.16*inside)*up-.116)*smoothstep(.004,.085,lambert)
                         *(1-sunlit)*(1-smoothstep(.15,.44,x));
    value+=.023*inside*smoothstep(.14,.31,reflectY)*(1-smoothstep(.10,.23,x));
    value-=.012*inside*smoothstep(.135,.26,value)*(1-smoothstep(.35,.52,value));
    value=clamp(value,.025,.981);

    float3 c=mixPigment(value,bodyChroma,light,lightTint,purity,chromatic,
                        outdoor,keyStrength,gloss,up,sunlit,thin);
    float3 bounceColor=chroma(softSource);
    c+=adaptation*contact*(.12+.23*up)*value*clamp(bounceColor,-.37,.37)*(1-gloss);
    // Conductors inherit colour from both their Fresnel reflectance and
    // the incident radiance. Don't let the diffuse shadow wash erase it.
    float3 specTint=chroma(light)+(.22+.24*metal)*chroma(f0.rgb);
    float3 conductor=limitGamut(value,value*specTint*(1.17-.15*roughness));
    c=lerp(c,conductor,specWeight*(.35+.42*smoothstep(.012,.12,lambert)));
    // Preserve the measured luma and pigment of occluded surfaces. The
    // illustrated response still shapes bright areas and fine structure.
    float diffuse=through ? 0. : (1-gloss)*(1-smoothstep(.4,.86,specWeight));
    float receiverWeight;
    float3 roomResponse=shelteredResponse(tracedLight,softBounce,total,Y(meanDirect*reduction),
                                          diffuseScale,diffuse,recess,receiverWeight);
    c=lerp(c,roomResponse,shelter*receiverWeight);

#ifdef BISTRO_NIGHT
    float nightOpen=smoothstep(.0008,.048,energy);
    if (nightOpen>.0001) {
        float3 exterior=nightSurface(tracedLight,body,f0.rgb,N,position,R,roughness,gloss,
                                     smoothstep(.0,.07,lambert),contact,recess,thin,grazing,purity);
        c=lerp(c,exterior,nightOpen);
    }
#endif
    // Broad sky reflections, a narrow warm strip from the key and a fine
    // grazing highlight. Reflections follow the eye on curved surfaces.
    float3 accent=lerp(float3(.94,.97,1.),float3(1,.80,.52),1-outdoor);
    accent*=1+.63*specWeight*clamp(specTint,-.78,.78);
#ifdef BISTRO_NIGHT
    accent*=lerp(1.,float3(.32,.46,.72),nightOpen);
#endif
    float skyRim=exp2(-lerp(32.,10.,roughness)*abs(R.y-.26));
    float keyGlint=pow(saturate(dot(R,frame[4].xyz)),lerp(54.,9.,roughness));
    float clearcoat=polish*(.32+.68*reflectedShare);
    float sheen=clearcoat*(.28+.72*cavity)*(1-.68*shelter);
    c+=sheen*(accent*(.33*skyRim+.32*keyGlint)+float3(.045,.081,.089)*smoothstep(.16,.7,R.y));
    // Catch lights on curved, lit surfaces. A flat polished plane has a
    // much smaller footprint in normal space and keeps its broad tone.
    float curvature=smoothstep(.008,.29,abs(s.bend)+s.relief);
    float glint=clearcoat*curvature*smoothstep(.08,.66,lambert)*(1-.45*shelter);
    c+=accent*(.13*sheen+.27*glint)*smoothstep(.18,.68,R.y+.34*up);
    // Suppress drawn silhouettes where there is little light. A real
    // recess has local occlusion or a concave bend as well as a boundary.
    float edgeTone=smoothstep(.055,.44,Y(c));
    float joint=saturate(1.12*recess+.65*max(0.,-s.bend));
    float lineWeight=lerp(.19+.38*joint,1.,edgeTone);
    float formWeight=lerp(.46+.23*joint,1.,edgeTone);
    float ridge=max(s.crease,s.relief);
    float edgeLight=(.16+.21*inside)*ridge*(1-.52*shelter)*formWeight;
    c+=accent*edgeLight*pow(up,3)*cavity*(1-.53*smoothstep(.5,1.,value))*(1-.59*thin);
    c*=1-s.relief*(.081*formWeight);
    float stroke=smoothstep(.10,.60,abs(s.bend))*(1-.47*thin)*formWeight;
    c*=1-min(.34,-min(s.bend,0.0)*.45)*stroke;
    c+=accent*max(s.bend,0.)*.16*stroke*(.32+.68*polish);
    c+=grazing*grazing*grazing*grazing*(.018+.14*gloss)*accent*(.38+.62*cavity)*(1-.60*shelter);
    c*=1-s.crease*(.51-.33*thin)*(through?.17:1.)*lineWeight;
    c+=accent*((.284+.115*inside)*s.gleam)*smoothstep(.005,.115,lambert)*(1-.69*thin)*(through?.25:1.)*(1-.46*shelter)*formWeight;
    float highlight=0;
    if (through) {
        float glassDepth=nearZ*farZ/(farZ-glassZ[p]*(farZ-nearZ));
        float3 glassPosition=frame[cam].xyz+ray*glassDepth;
        float4 glassGuide=glaze[p];
        float3 artistic=glassLight(c,glassPosition,V,glassGuide,s.glassEdge,eyeSky);
        // Pull the original HDR transmission directly from the ray pass.
        // Changes vs. the opaque buffer include both reflected objects and
        // displaced background. Emphasise only a bounded positive return.
        float3 behind=max(0.,opaqueRadiance[p].rgb);
        float3 change=max(0.,incident-behind);
        float3 traced=transportResponse(incident+change*(.28/(1+4.*Y(change))));
        float strength=.43+.30*shelter+.14*glassGuide.a;
        c=lerp(artistic,traced,strength);
    } else if (specWeight>.075) {
        float weight=smoothstep(.075,.56,specWeight)*(.48+.52*polish);
        float3 points;
        float3 incoming=reflectedLight(position,R,roughness,curvature,probe,points);
        float3 finish=lerp(1.,sqrt(saturate(f0.rgb/max(.001,maxC(f0.rgb)))),.65);
        float response=weight*(.24+.76*contact)*(.71+.29*polish);
        // A wide coloured shoulder and a narrow source glint share the
        // same reflection direction. Preserve pigment in the half-tones.
        float alloy=metal*weight*(.38+.62*curvature)*(1-.55*shelter);
        float roll=smoothstep(-.58,.47,R.y);
        float3 surround=lerp(float3(.62,.91,1.),float3(1.,.86,.60),roll);
        float3 turnTint=chroma(surround)*(.59+.41*inside);
        float mid=smoothstep(.09,.35,value)*(1-smoothstep(.62,.93,value));
        c+=alloy*mid*value*(turnTint+.29*chroma(f0.rgb));
        c*=1-.17*alloy*mid*(1-smoothstep(.03,.33,Y(points)));
        c+=response*incoming*finish*(1-.58*smoothstep(.38,.91,value))*(1-.69*shelter);
        float3 pointLight=points*lerp(finish,1.,.55)*response*(.19+.72*metal)*(.55+.45*curvature)*(1-.26*shelter);
        highlight=Y(pointLight);
        c+=pointLight;
        // Keep the colour of the conductor under the glint. The small
        // reflected source itself approaches the emitter spectrum.
        float hot=smoothstep(.08,.40,highlight)*smoothstep(.49,.99,maxC(c));
        c=lerp(c,maxC(c)*lerp(1.,normalize(points+.0001)*1.73,.39),hot*.73);
    }
    // Reserve white for sources and very small accents. Roll the peak of
    // the reflected colour as a unit so a saturated channel keeps its hue.
#ifdef BISTRO_NIGHT
    // A viewer out in the cool ambient light can see farther into a
    // warm enclosure. Use the continuous difference in sky visibility.
    float adaptationNight=eyeSky*(1-nightOpen);
    c*=1+.25*adaptationNight*(1-smoothstep(.18,.89,Y(c)));
#endif
    float peak=maxC(c);
    float knee=.907-.047*inside+.065*smoothstep(.05,.35,highlight);
    float shoulder=max(0.,peak-knee);
    float range=1.007-knee;
    c*=(peak-shoulder+range*(1-exp(-shoulder/range)))/max(.0001,peak);

    // Retain the spectrum of each fixture as its centre rolls toward white.
    float3 lamp=emit[p];
    float3 luminousColor=sqrt(saturate(lamp/max(.001,maxC(lamp))));
    float core=saturate(.08+.34*smoothstep(0.,6.6,total)+.41*saturate(-N.y));
#ifdef BISTRO_NIGHT
    luminous=smoothstep(.04,.50,maxC(lamp));
    core=lerp(core,.60,.57);
    // Aerial perspective attenuates distant, exposed surfaces only.
    float haze=(1-exp2(-.016*max(0.,length(ray)*z-4.)))*nightOpen;
    c=lerp(c,float3(.141,.234,.403),haze);
#endif
    luminousColor=lerp(luminousColor,1.,core)*(.93+.07*core);
    c=lerp(c,luminousColor,luminous);
    c=saturate(c);
    painted[p]=float4(c*c,1);
}
