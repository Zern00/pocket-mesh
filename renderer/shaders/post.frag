#version 450
layout(location=0) in vec2 texcoord;
layout(location=0) out vec4 color;
layout(set=0,binding=0) uniform sampler2D sceneColor;
layout(set=0,binding=1) uniform sampler2D normals;
layout(set=0,binding=2) uniform usampler2D ids;
layout(set=0,binding=3) uniform sampler2D depthMap;
layout(push_constant) uniform Post {vec4 options;} settings;
void main(){
    vec2 uv=vec2(texcoord.x,settings.options.w>0.5?1.0-texcoord.y:texcoord.y);
    vec3 rgb=texture(sceneColor,uv).rgb;
    if(settings.options.y>0.5) rgb=rgb/(rgb+vec3(1.0));
    if(settings.options.z<0.5)rgb=pow(max(rgb,vec3(0)),vec3(1.0/2.2));
    int mode=int(settings.options.x);
    if(mode==1)rgb=texture(normals,uv).rgb;
    if(mode==2)rgb=fract(float(texture(ids,uv).r)*vec3(0.37,0.63,0.89));
    if(mode==3)rgb=vec3(texture(depthMap,uv).r);
    color=vec4(rgb,1.0);
}
