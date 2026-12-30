layout(push_constant, std430) uniform Object {
    mat4 rotation;
    vec4 tint;
    vec4 params;
    vec4 clipScale;
    vec4 clipOffset;
} object;
