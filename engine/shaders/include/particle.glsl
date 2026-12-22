#ifndef ENGINE_PARTICLE_GLSL
#define ENGINE_PARTICLE_GLSL
// Requires: #extension GL_EXT_buffer_reference : require
// Particles (ParticleWorld render data). Mirrors Engine::GpuParticle / GpuRibbonPoint
// (ParticleWorld.h) and ParticlePush (ParticleRenderer.cpp).
#include "frame.glsl"

struct Particle {
    vec3  position; // world
    float rotation; // radians
    vec4  color;    // HDR, a = opacity
    vec3  velocity; // meshes not aligned to the velocity: spin axis
    float frame;    // sprite sheet frame
    vec3  size;
    float age;      // 0..1 of its lifetime
};

struct RibbonPoint {
    vec3  position;
    float width;
    vec4  color;
    float u;
    uint  ribbon;
    float age;
    float pad1;
};

layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer ParticleBuffer { Particle p[]; };
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer RibbonBuffer { RibbonPoint p[]; };

// engine_shared.h (ParticleRenderer.cpp)
#define PARTICLE_SOFT         ENGINE_PARTICLE_SOFT
#define PARTICLE_TEXTURED     ENGINE_PARTICLE_TEXTURED
#define PARTICLE_ADDITIVE     ENGINE_PARTICLE_ADDITIVE
#define PARTICLE_SHADE        ENGINE_PARTICLE_SHADE  // meshes
#define PARTICLE_ALIGN        ENGINE_PARTICLE_ALIGN  // meshes: +Z along the velocity
#define PARTICLE_REPEAT       ENGINE_PARTICLE_REPEAT // ribbons tiled along their length

#define PARTICLE_SORTED       ENGINE_PARTICLE_SORTED // GPU emitters: draw order in pc.order

#define PARTICLE_MESH         ENGINE_PARTICLE_MESH

#define FACING_CAMERA   ENGINE_PARTICLE_FACING_CAMERA
#define FACING_VELOCITY ENGINE_PARTICLE_FACING_VELOCITY
#define FACING_AXIS     ENGINE_PARTICLE_FACING_AXIS
#define FACING_RIBBON   ENGINE_PARTICLE_FACING_RIBBON // ribbon draws

layout(buffer_reference, std430, buffer_reference_align = 8) readonly buffer ParticleOrder { uvec2 e[]; }; // key, slot

#ifndef PARTICLE_DATA
#define PARTICLE_DATA ParticleBuffer
#endif

layout(push_constant) uniform ParticlePush {
    FrameData     frame;
    PARTICLE_DATA data;      // particles or ribbon points
    uint          first;     // first element of this batch
    uint          texture;   // texture table entry
    uint          columns;   // sprite sheet
    uint          rows;
    uint          facing;
    uint          flags;
    float         stretch;   // velocity facing: extra length per m/s
    float         softness;  // meters
    vec4          axis;      // xyz: axis facing normal, w: camera fade distance
    uint          depthTexture;
    uint          material;  // meshes: absolute material index; custom materials: parameter block in `params`
    uint          count;     // elements in this batch
    float         pad0;
    ParticleOrder order;     // PARTICLE_SORTED
    MaterialParamBuffer params; // custom materials
} pc;

// Outside the clip volume: dead GPU particles (size 0) are rejected before any triangle setup.
const vec4 kNoPosition = vec4(2.0, 2.0, 2.0, 1.0);

// The particle drawn as instance `instance`.
uint ParticleIndex(uint instance)
{
    if ((pc.flags & PARTICLE_SORTED) != 0u) // not `?:`, which may read the null buffer
        return pc.first + pc.order.e[instance].y;
    return pc.first + instance;
}

// Motion vectors (TAA): UV motion since last frame from both frames' clip positions without
// jitter (viewport flips y). Particles move by their velocity over the frame time.
vec2 ParticleMotion(vec4 currentClip, vec4 previousClip)
{
    return (currentClip.xy / currentClip.w - previousClip.xy / previousClip.w) * vec2(0.5, -0.5);
}

// View distance of the reverse-Z, infinite-far depth buffer value.
float ViewDistanceFromDepth(float depth)
{
    return pc.frame.proj[3][2] / max(depth, 1.0e-7);
}

vec2 FlipbookUv(vec2 uv, float frame)
{
    const uint  columns = max(pc.columns, 1u);
    const uint  rows    = max(pc.rows, 1u);
    const uint  index   = uint(max(frame, 0.0)) % (columns * rows);
    return (uv + vec2(float(index % columns), float(index / columns))) / vec2(float(columns), float(rows));
}

#endif
