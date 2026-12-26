#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_nonuniform_qualifier : require
#include "bindless.glsl"
#include "frame.glsl"
#include "fog.glsl"
#include "sky.glsl"

layout(push_constant) uniform SkyPush {
    FrameData frame;
} pc;

layout(location = 0) in vec2 inNdc;
layout(location = 0) out vec4 outColor;

void main()
{
    const vec2 uv = vec2(inNdc.x, -inNdc.y) * 0.5 + 0.5;
    if (pc.frame.background.w > 0.0) {
        outColor = vec4(pc.frame.background.rgb, 1.0);
        return;
    }
    const vec3 dir = FogRayDirection(pc.frame, uv);

    const vec3 toSun = normalize(-pc.frame.sunDirection.xyz);
    const vec3 sun   = pc.frame.sunRadiance.rgb;
    const vec3 color = SkyRadiance(dir, toSun, sun, pc.frame.sky.x) + SunDisk(dir, toSun, sun);
    const vec4 fog   = ComputeFog(pc.frame, uv, FogRayOrigin(pc.frame, uv), dir, 0.0, true);
    outColor = vec4(color * fog.a + fog.rgb, 1.0);
}
