#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_nonuniform_qualifier : require
// Ribbons: a camera-facing strip through consecutive points of the same ribbon (6 vertices per
// segment; segments between two ribbons collapse).
#define PARTICLE_DATA RibbonBuffer
#ifdef CUSTOM_MATERIAL
#include "include/bindless.glsl"
#endif
#include "include/particle.glsl"
#ifdef CUSTOM_MATERIAL
#include "include/particle_material.glsl"
#endif

layout(location = 0) out vec4 outColor;
layout(location = 1) out vec2 outUv;
layout(location = 2) out float outViewDistance;
layout(location = 3) out vec2 outLocal; // y: -1..1 across the ribbon
layout(location = 4) out vec4 outCurrentClip;  // motion vectors: camera only (points carry no velocity)
layout(location = 5) out vec4 outPreviousClip;

// Half-width offset at point i, perpendicular to the ribbon and the view direction.
vec3 Side(uint i)
{
    const RibbonPoint point = pc.data.p[i];
    const uint end  = pc.first + pc.count;
    const uint prev = (i > pc.first && pc.data.p[i - 1].ribbon == point.ribbon) ? i - 1 : i;
    const uint next = (i + 1 < end && pc.data.p[i + 1].ribbon == point.ribbon) ? i + 1 : i;
    vec3 tangent = pc.data.p[next].position - pc.data.p[prev].position;
    if (dot(tangent, tangent) < 1.0e-12)
        tangent = vec3(0, 1, 0);
    vec3 side = cross(tangent, pc.frame.cameraPosition.xyz - point.position);
    if (dot(side, side) < 1.0e-12)
        side = cross(tangent, vec3(0, 0, 1));
    return normalize(side) * point.width * 0.5;
}

void main()
{
    const uint segment = pc.first + gl_VertexIndex / 6;
    const uint corner  = gl_VertexIndex % 6;
    const RibbonPoint a = pc.data.p[segment];
    const RibbonPoint b = pc.data.p[segment + 1];
    if (a.ribbon != b.ribbon) { // gap between two ribbons: degenerate, clipped
        gl_Position     = vec4(0.0, 0.0, -1.0, 1.0);
        outColor        = vec4(0.0);
        outUv           = vec2(0.0);
        outViewDistance = 0.0;
        outLocal        = vec2(0.0);
        outCurrentClip  = vec4(0.0, 0.0, 0.0, 1.0);
        outPreviousClip = vec4(0.0, 0.0, 0.0, 1.0);
#ifdef CUSTOM_MATERIAL
        outWorldPos      = vec3(0.0);
        outSurfaceNormal = vec3(0.0, 1.0, 0.0);
        outCenter        = vec3(0.0);
        outAge           = 0.0;
#endif
        return;
    }
    // Quad a-left, b-left, b-right / a-left, b-right, a-right.
    const bool atB  = corner == 1 || corner == 2 || corner == 4;
    const bool left = corner == 0 || corner == 1 || corner == 3;
    const uint index = atB ? segment + 1 : segment;
    const RibbonPoint point = atB ? b : a;
    const vec3 side     = Side(index);
    vec3       position = point.position + (left ? -side : side);
    const vec2 uv       = vec2(point.u, left ? 0.0 : 1.0);
#ifdef CUSTOM_MATERIAL
    // Across the ribbon and towards the camera.
    const vec3 toCamera = pc.frame.cameraPosition.xyz - point.position;
    vec3       normal   = toCamera - side * (dot(toCamera, side) / max(dot(side, side), 1.0e-12));
    normal = dot(normal, normal) > 1.0e-12 ? normalize(normal) : vec3(0.0, 1.0, 0.0);
    const vec3 previous = ApplyParticleMaterial(point.position, normal, uv, point.color, point.age, vec3(0.0), position);
#else
    const vec3 previous = position;
#endif
    gl_Position     = pc.frame.viewProj * vec4(position, 1.0);
    outCurrentClip  = pc.frame.unjitteredViewProj * vec4(position, 1.0);
    outPreviousClip = pc.frame.prevViewProj * vec4(previous, 1.0);
    outColor        = point.color;
    outUv           = uv;
    outViewDistance = -(pc.frame.view * vec4(position, 1.0)).z;
    outLocal        = vec2(0.0, left ? -1.0 : 1.0);
}
