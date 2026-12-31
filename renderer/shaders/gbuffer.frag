#version 450
#include "object.glsl"
layout(location=0) in vec3 worldNormal;
layout(location=1) in vec2 uv;
layout(set=1,binding=0) uniform sampler2D albedo;
layout(location=0) out vec4 encodedNormal;
layout(location=1) out uint objectId;
void main(){
    if (texture(albedo,uv).a < object.params.y) discard;
    encodedNormal=vec4(normalize(worldNormal)*0.5+0.5,1);
    objectId=uint(object.params.x);
}
