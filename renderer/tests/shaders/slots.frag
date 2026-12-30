#version 450
layout(set=0, binding=1, std430) readonly buffer FragmentData { vec4 value; } b;
layout(location=0) in float fromVertex;
layout(location=0) out vec4 color;
void main() {
    color = vec4(fromVertex, b.value.x, 0, 1);
}
