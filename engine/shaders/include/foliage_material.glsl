#ifndef ENGINE_FOLIAGE_MATERIAL_GLSL
#define ENGINE_FOLIAGE_MATERIAL_GLSL
// Custom materials on terrain foliage (foliage.frag, foliage_depth.glsl, foliage_shadow.frag with
// CUSTOM_MATERIAL). The layer's color is the Particle Color. Requires foliage.glsl.
#define MATERIAL_PARAM_BUFFER pc.params
#include "material_common.glsl"
#include "material.generated.glsl"
#include "material_surface.glsl"

MaterialResult EvaluateFoliageMaterial(vec3 worldPos, vec3 normal, vec2 uv, vec3 root, vec3 color)
{
    MaterialContext ctx = MaterialContextOf(worldPos, normal, uv, root, pc.frame.materialTime.x, 0u);
    ctx.screenUV      = gl_FragCoord.xy * pc.frame.ssrParams.zw;
    ctx.pixelDepth    = -(pc.frame.view * vec4(worldPos, 1.0)).z;
    ctx.particleColor = vec4(color, 1.0);
    MaterialResult r = EvaluateMaterial(ctx);
#ifndef MATERIAL_READS_PARTICLE_COLOR
    r.baseColor *= color;
#endif
    return r;
}

#endif
