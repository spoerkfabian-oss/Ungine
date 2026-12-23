#ifndef ENGINE_TERRAIN_DEPTH_GLSL
#define ENGINE_TERRAIN_DEPTH_GLSL
// Body of terrain_depth.frag / terrain_depth_id.frag (the latter defines TERRAIN_ENTITY_ID):
// depth + normal prepass of the terrain.
#include "terrain.glsl"
#include "terrain_layers.glsl"
#ifdef CUSTOM_MATERIAL
#include "terrain_material.glsl"
#endif

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec2 inLocal;
layout(location = 2) in vec4 inCurrentClip;
layout(location = 3) in vec4 inPreviousClip;

layout(location = 0) out vec4 outNormal;   // view space normal, w: roughness (SSR)
layout(location = 1) out vec2 outVelocity;
#ifdef TERRAIN_ENTITY_ID
layout(location = 2) out uint outEntity;
#endif

void main()
{
    TerrainBuffer t = pc.terrain;
    if (TerrainHole(t, inLocal))
        discard;
    const vec3 N = TerrainNormal(t, inLocal);
#ifdef CUSTOM_MATERIAL
    const MaterialResult r = EvaluateTerrainMaterial(t, inWorldPos, inLocal, TerrainFrame(N), false);
    if (MaterialMaskDiscard(r, 0u))
        discard;
    const float roughness = r.roughness;
#else
    // Roughness of the splat mix (layer constants; textures only in the lighting pass).
    float w[8];
    TerrainWeights(t, inLocal, w);
    const float roughness = TerrainMixConstants(t, N, w).roughness;
#endif
    outNormal   = vec4(normalize(mat3(pc.frame.view) * N), clamp(roughness, 0.045, 1.0));
    outVelocity = TerrainMotionVector(inCurrentClip, inPreviousClip);
#ifdef TERRAIN_ENTITY_ID
    outEntity = t.info.y;
#endif
}

#endif
