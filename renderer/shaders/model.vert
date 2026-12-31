#version 450
layout(location=0) in vec3 position;
layout(location=1) in vec3 normal;
#ifdef HAS_UV0
layout(location=2) in vec2 uv0;
#endif
#ifdef HAS_TANGENT
layout(location=3) in vec4 tangent;
#endif
#ifdef HAS_COLOR0
layout(location=4) in vec4 vertexColor;
#endif
#ifdef HAS_UV1
layout(location=5) in vec2 uv1;
#endif
layout(set=0,binding=0,std140) uniform Camera {
    mat4 viewProjection;
    vec4 eye;
} camera;
layout(push_constant, std430) uniform Object {
    mat4 model;
    uint objectId;
} object;
layout(location=0) out vec3 worldNormal;
layout(location=1) out vec4 texcoords;
layout(location=2) out vec4 tint;
layout(location=3) out vec4 worldTangent;
layout(location=4) out vec3 toEye;
layout(location=5) flat out uint id;
void main() {
    vec4 world = object.model * vec4(position,1);
    gl_Position = camera.viewProjection * world;
    toEye = camera.eye.xyz - world.xyz;
    mat3 m = mat3(object.model);
    mat3 cof = mat3(cross(m[1],m[2]),cross(m[2],m[0]),cross(m[0],m[1]));
    float orientation = sign(dot(m[0],cof[0]));
    worldNormal = normalize(cof * normal * orientation);
    id = object.objectId;
    texcoords = vec4(0);
    tint = vec4(1);
    worldTangent = vec4(0);
#ifdef HAS_UV0
    texcoords.xy = uv0;
#endif
#ifdef HAS_TANGENT
    worldTangent = vec4(normalize(m * tangent.xyz), tangent.w * orientation);
#endif
#ifdef HAS_COLOR0
    tint = vertexColor;
#endif
#ifdef HAS_UV1
    texcoords.zw = uv1;
#endif
}
