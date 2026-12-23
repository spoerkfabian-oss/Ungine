#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_nonuniform_qualifier : require
// Terrain lighting pass (depth EQUAL after the prepass): splat-mapped layers, triplanar on steep
// slopes, or a custom material; the shared forward lighting (decals, shadows, lights, IBL, SSR, AO, fog).
#include "terrain.glsl"
#include "shading.glsl"
#include "terrain_layers.glsl"
#ifdef CUSTOM_MATERIAL
#include "terrain_material.glsl"
#endif

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec2 inLocal;
layout(location = 2) in vec4 inCurrentClip;
layout(location = 3) in vec4 inPreviousClip;

layout(location = 0) out vec4 outColor;

void main()
{
    TerrainBuffer t = pc.terrain;
    if (TerrainHole(t, inLocal))
        discard;
    const vec3 geom = TerrainNormal(t, inLocal);

    SurfaceSample surface;
    surface.worldPos   = inWorldPos;
    surface.geomNormal = geom;
#ifdef CUSTOM_MATERIAL
    const mat3           tbn = TerrainFrame(geom);
    const MaterialResult r   = EvaluateTerrainMaterial(t, inWorldPos, inLocal, tbn, true);
    if (MaterialMaskDiscard(r, 0u))
        discard;
#ifdef MATERIAL_UNLIT
    outColor = vec4(ApplyFog(pc.frame, max(r.emissive, vec3(0.0)), gl_FragCoord.xy * pc.frame.ssrParams.zw, inWorldPos), 1.0);
    return;
#endif
    surface.N          = MaterialShadingNormal(r, tbn);
    surface.base       = clamp(r.baseColor, 0.0, 1.0);
    surface.metallic   = clamp(r.metallic, 0.0, 1.0);
    surface.roughness  = clamp(r.roughness, 0.045, 1.0);
    surface.emissive   = max(r.emissive, vec3(0.0));
    surface.occlusion  = clamp(r.occlusion, 0.0, 1.0);
#else
    float w[8];
    TerrainWeights(t, inLocal, w);
    const TerrainLayerMix m = TerrainMix(t, inWorldPos, geom, w);
    surface.N          = m.normal;
    surface.base       = m.base;
    surface.metallic   = clamp(m.metallic, 0.0, 1.0);
    surface.roughness  = clamp(m.roughness, 0.045, 1.0);
    surface.emissive   = vec3(0.0);
    surface.occlusion  = clamp(m.occlusion, 0.0, 1.0);
#endif
    outColor = vec4(ShadeSurface(pc.frame, surface, true), 1.0);
}
