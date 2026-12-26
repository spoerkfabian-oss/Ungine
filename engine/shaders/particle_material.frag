#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_nonuniform_qualifier : require
// Custom (node graph) materials on sprites, ribbons and mesh particles; only compiled with
// CUSTOM_MATERIAL. The particle's color multiplies the material's color and opacity unless the
// graph reads it itself (Particle Color node). Soft edges, camera fade and fog as in particle.frag.
#include "include/bindless.glsl"
#include "include/particle.glsl"
vec4 SampleMaterial(uint entry, uint samplerIndex, vec2 uv) // surface.glsl
{
    return SampleTexture(pc.frame.textureTable.slot[entry], samplerIndex, uv);
}
#include "include/shading.glsl"
#include "include/surface.glsl"
#define MATERIAL_PARAM_BUFFER pc.params
#include "include/material_common.glsl"
#include "material.generated.glsl"
#include "include/material_surface.glsl"

layout(location = 0) in vec4 inColor;
layout(location = 1) in vec2 inUv;
layout(location = 2) in float inViewDistance;
layout(location = 4) in vec4 inCurrentClip;
layout(location = 5) in vec4 inPreviousClip;
layout(location = 6) in vec3 inWorldPos;
layout(location = 7) in vec3 inNormal; // sprites and ribbons: towards the camera
layout(location = 8) flat in vec3 inCenter;
layout(location = 9) in float inAge;
layout(location = 0) out vec4 outColor;
layout(location = 1) out vec4 outVelocity; // blended by coverage (alpha) over the opaque motion

void main()
{
    mat3 tbn = CotangentFrame(normalize(inNormal), inWorldPos, inUv);
    if ((pc.flags & PARTICLE_MESH) != 0u && !gl_FrontFacing) // two-sided meshes
        tbn = -tbn;
    MaterialContext ctx = MaterialContextOf(inWorldPos, tbn[2], inUv, inCenter, pc.frame.materialTime.x, pc.material);
    ctx.screenUV      = gl_FragCoord.xy * pc.frame.ssrParams.zw;
    ctx.pixelDepth    = inViewDistance;
    ctx.particleColor = inColor;
    ctx.particleAge   = inAge;
    MaterialResult r = EvaluateMaterial(ctx);
    if (MaterialMaskDiscard(r, pc.material))
        discard;
#if MATERIAL_BLEND_MODE == MATERIAL_TRANSLUCENT || MATERIAL_BLEND_MODE == MATERIAL_ADDITIVE
    float alpha = r.opacity;
#else
    float alpha = 1.0;
#endif
#ifndef MATERIAL_READS_PARTICLE_COLOR
    r.baseColor *= inColor.rgb;
    r.emissive  *= inColor.rgb;
    alpha       *= inColor.a;
#endif
    if ((pc.flags & PARTICLE_SOFT) != 0u && pc.softness > 0.0) {
        const float depth = texelFetch(sampler2D(uTextures[nonuniformEXT(pc.depthTexture)], uSamplers[SAMPLER_NEAREST_CLAMP]),
                                       ivec2(gl_FragCoord.xy), 0).r;
        alpha *= clamp((ViewDistanceFromDepth(depth) - inViewDistance) / pc.softness, 0.0, 1.0);
    }
    if (pc.axis.w > 0.0)
        alpha *= clamp((inViewDistance - pc.frame.clusterDepth.x) / pc.axis.w, 0.0, 1.0);
    alpha = clamp(alpha, 0.0, 1.0);
    if (alpha <= 0.0)
        discard;

    vec3       color = max(r.emissive, vec3(0.0));
    const vec4 fog   = ComputeFogAtDepth(pc.frame, ctx.screenUV, inViewDistance);
#ifdef MATERIAL_UNLIT
    color = color * fog.a + fog.rgb;
#else
    SurfaceSample surface;
    surface.worldPos   = inWorldPos;
    surface.geomNormal = tbn[2];
    surface.N          = MaterialShadingNormal(r, tbn);
    surface.base       = clamp(r.baseColor, 0.0, 1.0);
    surface.metallic   = clamp(r.metallic, 0.0, 1.0);
    surface.roughness  = clamp(r.roughness, 0.045, 1.0);
    surface.emissive   = color;
    surface.occlusion  = clamp(r.occlusion, 0.0, 1.0);
    color = ShadeSurface(pc.frame, surface, false); // fog applied
#endif
#if MATERIAL_BLEND_MODE == MATERIAL_ADDITIVE // ONE / ONE: premultiplied, fog only dims
    color = max(color - fog.rgb, vec3(0.0)) * alpha;
#endif
    outColor    = vec4(color, alpha);
    outVelocity = vec4(ParticleMotion(inCurrentClip, inPreviousClip), 0.0, alpha);
}
