#type vertex
#version 420 core
#line 3

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec2 aUv;

layout(location = 0) out vec2 Uv;

void main()
{
    Uv = aUv;
    gl_Position = vec4(aPos, 1.0);
}

#type fragment
#version 420 core
#line 18

layout(location = 0) in vec2 Uv;

layout(binding = 0) uniform sampler2D u_tex;

layout(location = 0) out vec4 outColor;

void main()
{
    const vec3 hdr = texture(u_tex, Uv).rgb;

    // tone map on luma, then gamma
    const float luma = dot(hdr, vec3(0.2126, 0.7152, 0.0722));
    const vec3 ldr = luma > 0.0 ? hdr * ((1.0 - exp(-luma)) / luma) : vec3(0.0);
    outColor = vec4(pow(ldr, vec3(1.0 / 2.2)), 1.0);
}
