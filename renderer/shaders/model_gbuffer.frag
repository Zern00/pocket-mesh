#version 450
#include "material.glsl"
layout(location=0) out vec4 encodedNormal;
layout(location=1) out uint objectId;
void main() {
    albedo();
    encodedNormal = vec4(surfaceNormal()*0.5+0.5,1);
    objectId = id;
}
