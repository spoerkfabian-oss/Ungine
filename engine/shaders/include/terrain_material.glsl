#ifndef ENGINE_TERRAIN_MATERIAL_GLSL
#define ENGINE_TERRAIN_MATERIAL_GLSL
// Custom materials on terrain (terrain.frag, terrain_depth.glsl with CUSTOM_MATERIAL): the graph
// replaces the surface; the Terrain nodes give it the painted layers. Requires terrain_layers.glsl.
#define MATERIAL_PARAM_BUFFER pc.params
#include "material_common.glsl"
#include "material.generated.glsl"
#include "material_surface.glsl"

// u along +X, v along +Z, as the texture coordinates (world x, z in meters).
mat3 TerrainFrame(vec3 n)
{
    return mat3(normalize(vec3(1.0, 0.0, 0.0) - n * n.x), normalize(vec3(0.0, 0.0, 1.0) - n * n.z), n);
}

// `textures`: false = the layers' constants instead of their textures (depth prepass).
MaterialResult EvaluateTerrainMaterial(TerrainBuffer t, vec3 worldPos, vec2 local, mat3 tbn, bool textures)
{
    const vec3 center = t.origin.xyz + vec3(0.5 * t.origin.w, 0.0, 0.5 * t.origin.w);
    MaterialContext ctx = MaterialContextOf(worldPos, tbn[2], worldPos.xz, center, pc.frame.materialTime.x, 0u);
    ctx.screenUV   = gl_FragCoord.xy * pc.frame.ssrParams.zw;
    ctx.pixelDepth = -(pc.frame.view * vec4(worldPos, 1.0)).z;
#ifdef MATERIAL_READS_TERRAIN
    TerrainWeights(t, local, ctx.terrainWeights);
    TerrainLayerMix m = TerrainMixConstants(t, tbn[2], ctx.terrainWeights);
    if (textures)
        m = TerrainMix(t, worldPos, tbn[2], ctx.terrainWeights);
    ctx.terrain = MaterialTerrain(m.base, m.normal * tbn, m.metallic, m.roughness, m.occlusion);
#endif
    return EvaluateMaterial(ctx);
}

#endif
