layout(location=0) in vec3 worldNormal;
layout(location=1) in vec4 texcoords;
layout(location=2) in vec4 tint;
layout(location=3) in vec4 worldTangent;
layout(location=4) in vec3 toEye;
layout(location=5) flat in uint id;
layout(set=1,binding=0,std140) uniform Material {
    vec4 baseColor;
    vec4 surface; // metallic, roughness, normal scale, occlusion strength
    vec4 emissiveCutoff;
    vec4 maps; // sampled maps, UV1 mask, alpha mode, double sided
} material;
layout(set=1,binding=1) uniform sampler2D baseMap;
layout(set=1,binding=2) uniform sampler2D normalMap;
bool hasMap(int bit) { return (int(material.maps.x) & bit) != 0; }
vec2 uv(int bit) { return (int(material.maps.y) & bit) != 0 ? texcoords.zw : texcoords.xy; }
vec4 albedo() {
    vec4 c = material.baseColor * tint;
    if (hasMap(1)) c *= texture(baseMap, uv(1));
    if (material.maps.z == 1.0 && c.a < material.emissiveCutoff.w) discard;
    return c;
}
vec3 surfaceNormal() {
    vec3 n = normalize(worldNormal);
    if (hasMap(2) && abs(worldTangent.w) > 0.5) {
        vec3 t = normalize(worldTangent.xyz - n * dot(worldTangent.xyz,n));
        vec3 v = texture(normalMap, uv(2)).xyz * 2.0 - 1.0;
        v.xy *= material.surface.z;
        n = normalize(mat3(t,cross(n,t)*worldTangent.w,n)*v);
    }
    return material.maps.w > 0.0 && !gl_FrontFacing ? -n : n;
}
