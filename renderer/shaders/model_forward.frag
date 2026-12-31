#version 450
#include "material.glsl"
layout(set=1,binding=3) uniform sampler2D metallicRoughnessMap;
layout(set=1,binding=4) uniform sampler2D occlusionMap;
layout(set=1,binding=5) uniform sampler2D emissiveMap;
layout(location=0) out vec4 color;
void main() {
    vec4 c = albedo();
    vec3 n = surfaceNormal();
    vec2 mr = material.surface.xy;
    if (hasMap(4)) mr *= texture(metallicRoughnessMap,uv(4)).bg;
    float ao = hasMap(8) ? mix(1.0,texture(occlusionMap,uv(8)).r,material.surface.w) : 1.0;
    vec3 emission = material.emissiveCutoff.rgb;
    if (hasMap(16)) emission *= texture(emissiveMap,uv(16)).rgb;
    vec3 l = normalize(vec3(-0.35,0.55,0.9));
    vec3 v = normalize(toEye);
    vec3 h = normalize(l+v);
    float nl = max(dot(n,l),0.0);
    float nv = max(dot(n,v),0.001);
    float nh = max(dot(n,h),0.0);
    float a2 = pow(max(mr.y,0.06),4.0);
    float d = 1.0 + nh*nh*(a2-1.0);
    float distribution = a2 / (3.14159265*d*d);
    float visibility = 0.5 / max(nl*sqrt(nv*nv*(1.0-a2)+a2)+nv*sqrt(nl*nl*(1.0-a2)+a2),0.0001);
    vec3 f0 = mix(vec3(0.04),c.rgb,mr.x);
    vec3 fresnel = f0+(1.0-f0)*pow(1.0-clamp(dot(v,h),0.0,1.0),5.0);
    vec3 diffuse = c.rgb*(1.0-fresnel)*(1.0-mr.x)/3.14159265;
    vec3 result = (diffuse+fresnel*distribution*visibility)*nl*3.0 + c.rgb*ao*0.12 + emission;
    color = vec4(result, material.maps.z == 2.0 ? c.a : 1.0);
}
