#version 450
#include "object.glsl"
layout(location=0) in vec3 position;
layout(location=1) in vec3 normal;
layout(location=2) in vec2 texcoord;
layout(location=0) out vec3 worldNormal;
layout(location=1) out vec2 uv;
void main(){
    vec4 rotated = object.rotation * vec4(position, 1.0);
    gl_Position = rotated * object.clipScale + object.clipOffset;
    worldNormal = normalize(mat3(object.rotation) * normal);
    uv = texcoord;
}
