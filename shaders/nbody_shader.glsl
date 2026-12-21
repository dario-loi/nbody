#type vertex

#version 420 core

layout(location = 0) in vec2 aPos;
layout(location = 1) in vec3 aCol;
layout(location = 2) in vec2 aVel;

uniform float uScale;
uniform float uSpeedRef;
uniform float uAspect; // height / width

out vec3 vColor;
out float vBoost;

void main()
{
    const vec2 pos_trans = vec2(aPos.x * uAspect, aPos.y) / uScale;
    vColor = aCol;
    vBoost = clamp(0.3 + length(aVel) / uSpeedRef, 0.3, 4.0);
    gl_Position = vec4(pos_trans.x, pos_trans.y, 0.0, 1.0);
}

#type fragment

#version 420 core

layout(location = 0) out vec4 FragColor;

in vec3 vColor;
in float vBoost;

uniform float uIntensity;

void main()
{
    const float r = length(gl_PointCoord * 2.0 - 1.0);
    const float falloff = exp(-4.0 * r * r);

    FragColor = vec4(vColor, uIntensity * vBoost * falloff);
}
