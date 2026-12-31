#version 450
layout(set=0, binding=0, std430) readonly buffer VertexData { vec4 value; } a;
layout(location=0) out float fromVertex;
void main() {
    vec2 uv = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    gl_Position = vec4(uv * 2.0 - 1.0, 0.5, 1.0);
    fromVertex = a.value.x;
}
