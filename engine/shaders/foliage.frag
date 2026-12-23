#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_nonuniform_qualifier : require
// Foliage lighting pass (depth EQUAL after the prepass): the shared forward lighting.
#include "include/foliage.glsl"
#include "include/shading.glsl"
#ifdef CUSTOM_MATERIAL
vec4 SampleMaterial(uint entry, uint samplerIndex, vec2 uv) // surface.glsl
{
    return SampleTexture(pc.frame.textureTable.slot[entry], samplerIndex, uv);
}
#include "include/surface.glsl"
#include "include/foliage_material.glsl"
layout(location = 6) flat in vec3 inRoot;
#endif

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec4 inColor;
layout(location = 3) in vec2 inUv;
layout(location = 4) in vec4 inCurrentClip;
layout(location = 5) in vec4 inPreviousClip;

layout(location = 0) out vec4 outColor;

void main()
{
    FoliageLayerBuffer layer = pc.layer;
#ifdef CUSTOM_MATERIAL
    mat3 tbn = CotangentFrame(normalize(inNormal), inWorldPos, inUv);
    if (layer.info.x == FOLIAGE_MESH && !gl_FrontFacing)
        tbn = -tbn;
    const MaterialResult r = EvaluateFoliageMaterial(inWorldPos, tbn[2], inUv, inRoot, inColor.rgb);
    if (MaterialMaskDiscard(r, 0u))
        discard;
#ifdef MATERIAL_UNLIT
    outColor = vec4(ApplyFog(pc.frame, max(r.emissive, vec3(0.0)), gl_FragCoord.xy * pc.frame.ssrParams.zw, inWorldPos), 1.0);
#else
    SurfaceSample surface;
    surface.worldPos   = inWorldPos;
    surface.geomNormal = tbn[2];
    surface.N          = MaterialShadingNormal(r, tbn);
    surface.base       = clamp(r.baseColor, 0.0, 1.0);
    surface.metallic   = clamp(r.metallic, 0.0, 1.0);
    surface.roughness  = clamp(r.roughness, 0.045, 1.0);
    surface.emissive   = max(r.emissive, vec3(0.0));
    surface.occlusion  = clamp(r.occlusion, 0.0, 1.0) * inColor.a;
    outColor = vec4(ShadeSurface(pc.frame, surface, true), 1.0);
#endif
#else
    vec3  base      = inColor.rgb;
    float roughness = 0.85, metallic = 0.0;
    vec3  emissive  = vec3(0.0);
    vec3  N         = normalize(inNormal);
    if (layer.info.x == FOLIAGE_CARDS) {
        if (layer.info.y != TERRAIN_NO_TEXTURE)
            base *= TerrainSample(layer.info.y, inUv).rgb;
    } else if (layer.info.x == FOLIAGE_MESH) {
        const Material m = pc.frame.materials.m[pc.material];
        base *= m.baseColorFactor.rgb * SampleTexture(pc.frame.textureTable.slot[m.baseColorTexture], m.samplerIndex, inUv).rgb;
        roughness = m.roughness;
        metallic  = m.metallic;
        emissive  = m.emissiveFactor.rgb;
        if (!gl_FrontFacing)
            N = -N;
    }
    SurfaceSample surface;
    surface.worldPos   = inWorldPos;
    surface.geomNormal = N;
    surface.N          = N;
    surface.base       = base;
    surface.metallic   = clamp(metallic, 0.0, 1.0);
    surface.roughness  = clamp(roughness, 0.045, 1.0);
    surface.emissive   = emissive;
    surface.occlusion  = inColor.a;
    outColor = vec4(ShadeSurface(pc.frame, surface, true), 1.0);
#endif
}
