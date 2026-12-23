#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_nonuniform_qualifier : require
#include "include/foliage.glsl"

layout(location = 0) out vec2 outUv;
layout(location = 1) out vec3 outWorldPos; // 1-4: custom materials
layout(location = 2) out vec3 outNormal;
layout(location = 3) out vec3 outColor;
layout(location = 4) flat out vec3 outRoot;

// Sun cascade depth: the same instances as the camera (thinning follows the camera distance).
void main()
{
    const FoliageVertex v = FoliageVertexOf(gl_InstanceIndex, gl_VertexIndex);
    outUv       = v.uv;
    outWorldPos = v.world;
    outNormal   = v.normal;
    outColor    = v.color;
    outRoot     = v.root;
    gl_Position = v.visible ? pc.frame.cascadeViewProj[pc.cascade] * vec4(v.world, 1.0) : vec4(0.0, 0.0, 0.0, 1.0);
}
