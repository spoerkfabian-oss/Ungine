#ifndef ENGINE_PARTICLE_MATERIAL_GLSL
#define ENGINE_PARTICLE_MATERIAL_GLSL
// Vertex side of custom materials on particles (particle.vert, particle_ribbon.vert,
// particle_mesh.vert compiled with CUSTOM_MATERIAL). Requires bindless.glsl and particle.glsl.
#define MATERIAL_PARAM_BUFFER pc.params
#include "material_common.glsl"
#include "material.generated.glsl"

layout(location = 6) out vec3 outWorldPos;
layout(location = 7) out vec3 outSurfaceNormal;
layout(location = 8) flat out vec3 outCenter;
layout(location = 9) out float outAge;

// Writes the outputs above and applies the world position offset. `motion`: distance since last
// frame. Returns last frame's position.
vec3 ApplyParticleMaterial(vec3 center, vec3 normal, vec2 uv, vec4 color, float age, vec3 motion, inout vec3 position)
{
    vec3 previous = position - motion;
#ifdef MATERIAL_HAS_WPO
    MaterialContext ctx = MaterialContextOf(position, normal, uv, center, pc.frame.materialTime.x, pc.material);
    ctx.particleColor = color;
    ctx.particleAge   = age;
    MaterialContext before = ctx;
    before.worldPos       = previous;
    before.objectPosition = center - motion;
    before.time           = pc.frame.materialTime.y;
    position += EvaluateMaterialOffset(ctx);
    previous += EvaluateMaterialOffset(before);
#endif
    outWorldPos      = position;
    outSurfaceNormal = normal;
    outCenter        = center;
    outAge           = age;
    return previous;
}

#endif
