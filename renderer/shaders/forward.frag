#version 450
#include "object.glsl"
layout(location=0) in vec3 worldNormal;
layout(location=1) in vec2 uv;
layout(set=0,binding=0,std140) uniform Lighting { vec4 direction; } light;
layout(set=1,binding=0) uniform sampler2D albedo;
layout(location=0) out vec4 color;
void main(){
    vec4 texel=texture(albedo,uv);
    if (texel.a < object.params.y) discard;
    float diffuse=max(0.0,dot(normalize(worldNormal),normalize(light.direction.xyz)));
    color=texel*object.tint;
    color.rgb*=mix(1.0,0.28+1.4*diffuse,light.direction.w);
}
