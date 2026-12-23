#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_nonuniform_qualifier : require
#include "include/foliage.glsl"
#ifdef CUSTOM_MATERIAL
#include "include/foliage_material.glsl"

layout(location = 1) in vec3 inWorldPos;
layout(location = 2) in vec3 inNormal;
layout(location = 3) in vec3 inColor;
layout(location = 4) flat in vec3 inRoot;
#endif

layout(location = 0) in vec2 inUv;

void main()
{
#ifdef CUSTOM_MATERIAL
    if (MaterialMaskDiscard(EvaluateFoliageMaterial(inWorldPos, normalize(inNormal), inUv, inRoot, inColor), 0u))
        discard;
#else
    if (FoliageAlpha(inUv) < 0.5)
        discard;
#endif
}
