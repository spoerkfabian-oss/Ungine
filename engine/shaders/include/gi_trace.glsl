#ifndef ENGINE_GI_TRACE_GLSL
#define ENGINE_GI_TRACE_GLSL
// The rays of the probes: light leaving the surface they meet (sun and lamps with shadow rays, glow,
// light that bounced before), or the sky. GI_RAY_QUERY: the graphics card's ray tracing finds the
// surface; otherwise a two-level tree of boxes in buffers does, on every card.
#include "bindless.glsl"
#include "frame.glsl"
#define TERRAIN_CUSTOM_PUSH

struct GiNode {
    vec3 lo;
    uint first; // inner node: left child (the right one follows); leaf: first triangle / instance
    vec3 hi;
    uint count; // 0: inner node
};
struct GiTriangle { // corners; w: vertex in the geometry pool (texture coordinates), terrain: weights of the 8 layers, 4 bits each
    vec3 a; uint ia;
    vec3 b; uint ib;
    vec3 c; uint ic;
};
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer GiNodeBuffer     { GiNode     n[]; };
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer GiTriangleBuffer { GiTriangle t[]; };
struct GiTerrainLayer { uvec4 textures; vec4 tint; vec4 material; }; // GpuTerrainLayer (terrain.glsl)
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer GiTerrainLayers { GiTerrainLayer l[8]; };

struct GiInstance {
    vec4 toObject[3]; // rows, world -> object
    GiNodeBuffer     nodes;
    GiTriangleBuffer triangles;
    GiTerrainLayers  layers; // terrain
    uint material; // geometry pool
    uint card;     // custom material: its average colors (GiScene.cards), ~0: none
    uint flags;
    uint pad0, pad1, pad2;
};
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer GiInstanceBuffer { GiInstance i[]; };

layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer GiScene {
    GiInstanceBuffer instances;
    GiNodeBuffer     tree; // over the instances
    uvec2            accelerationStructure;
    LightBuffer      lights;
    uint lightCount;
    uint instanceCount;
    uint cards;       // bindless slot
    uint cardsPerRow;
};

layout(push_constant) uniform GiTracePush {
    FrameData    frame;
    GiVolume     volume;
    GiScene      scene;
    GiRayBuffer  rays;
    GiSlotBuffer slots;
    uint  probeCount;
    uint  seed;
    float maxDistance;
} pc;

struct GiHit {
    float t;
    uint  instance;
    uint  triangle;
    vec2  bary;
};

#ifdef GI_RAY_QUERY
bool GiTrace(vec3 origin, vec3 dir, float tMax, bool any, out GiHit hit)
{
    hit = GiHit(tMax, 0u, 0u, vec2(0.0));
    if (pc.scene.instanceCount == 0u)
        return false;
    rayQueryEXT q;
    rayQueryInitializeEXT(q, accelerationStructureEXT(pc.scene.accelerationStructure),
                          gl_RayFlagsOpaqueEXT | (any ? gl_RayFlagsTerminateOnFirstHitEXT : 0u), 0xFF, origin, 0.0, dir, tMax);
    while (rayQueryProceedEXT(q)) {}
    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionTriangleEXT)
        return false;
    hit.t        = rayQueryGetIntersectionTEXT(q, true);
    hit.instance = rayQueryGetIntersectionInstanceCustomIndexEXT(q, true);
    hit.triangle = rayQueryGetIntersectionPrimitiveIndexEXT(q, true);
    hit.bary     = rayQueryGetIntersectionBarycentricsEXT(q, true);
    return true;
}
#else
// Distance to a box, or 1e30.
float GiBox(GiNode n, vec3 origin, vec3 inverse, float tMax)
{
    const vec3  t0 = (n.lo - origin) * inverse, t1 = (n.hi - origin) * inverse;
    const vec3  a = min(t0, t1), b = max(t0, t1);
    const float enter = max(max(a.x, a.y), max(a.z, 0.0)), leave = min(min(b.x, b.y), min(b.z, tMax));
    return enter <= leave ? enter : 1e30;
}

vec3 GiInverse(vec3 d) { return 1.0 / mix(d, vec3(1e-12), lessThan(abs(d), vec3(1e-12))); }

// The direction keeps its length: distances are the same in object space.
bool GiTraceInstance(uint index, vec3 origin, vec3 dir, bool any, inout GiHit hit)
{
    GiNodeBuffer     nodes     = pc.scene.instances.i[index].nodes;
    GiTriangleBuffer triangles = pc.scene.instances.i[index].triangles;
    const vec3 inverse = GiInverse(dir);
    uint stack[ENGINE_GI_STACK];
    int  top   = 0;
    uint node  = 0u;
    bool found = false;
    while (true) {
        const GiNode n = nodes.n[node];
        if (n.count > 0u) {
            for (uint k = 0u; k < n.count; ++k) {
                const GiTriangle tri = triangles.t[n.first + k];
                const vec3  e1 = tri.b - tri.a, e2 = tri.c - tri.a, p = cross(dir, e2);
                const float det = dot(e1, p);
                if (det == 0.0)
                    continue;
                const float inv = 1.0 / det;
                const vec3  s   = origin - tri.a;
                const float u   = dot(s, p) * inv;
                const vec3  q   = cross(s, e1);
                const float v   = dot(dir, q) * inv, t = dot(e2, q) * inv;
                if (u < 0.0 || v < 0.0 || u + v > 1.0 || t <= 0.0 || t >= hit.t)
                    continue;
                hit   = GiHit(t, index, n.first + k, vec2(u, v));
                found = true;
                if (any)
                    return true;
            }
        } else {
            const float l = GiBox(nodes.n[n.first], origin, inverse, hit.t), r = GiBox(nodes.n[n.first + 1u], origin, inverse, hit.t);
            if (min(l, r) < 1e30) {
                if (max(l, r) < 1e30 && top < ENGINE_GI_STACK)
                    stack[top++] = l <= r ? n.first + 1u : n.first;
                node = l <= r ? n.first : n.first + 1u;
                continue;
            }
        }
        if (top == 0)
            return found;
        node = stack[--top];
    }
    return found;
}

bool GiTrace(vec3 origin, vec3 dir, float tMax, bool any, out GiHit hit)
{
    hit = GiHit(tMax, 0u, 0u, vec2(0.0));
    if (pc.scene.instanceCount == 0u)
        return false;
    GiNodeBuffer tree = pc.scene.tree;
    const vec3 inverse = GiInverse(dir);
    uint stack[ENGINE_GI_STACK];
    int  top   = 0;
    uint node  = 0u;
    bool found = false;
    if (GiBox(tree.n[0], origin, inverse, tMax) >= 1e30)
        return false;
    while (true) {
        const GiNode n = tree.n[node];
        if (n.count > 0u) {
            for (uint k = 0u; k < n.count; ++k) {
                const uint index = n.first + k;
                const vec4 r0 = pc.scene.instances.i[index].toObject[0], r1 = pc.scene.instances.i[index].toObject[1],
                           r2 = pc.scene.instances.i[index].toObject[2];
                const vec3 o = vec3(dot(r0, vec4(origin, 1.0)), dot(r1, vec4(origin, 1.0)), dot(r2, vec4(origin, 1.0)));
                const vec3 d = vec3(dot(r0.xyz, dir), dot(r1.xyz, dir), dot(r2.xyz, dir));
                if (GiTraceInstance(index, o, d, any, hit)) {
                    found = true;
                    if (any)
                        return true;
                }
            }
        } else {
            const float l = GiBox(tree.n[n.first], origin, inverse, hit.t), r = GiBox(tree.n[n.first + 1u], origin, inverse, hit.t);
            if (min(l, r) < 1e30) {
                if (max(l, r) < 1e30 && top < ENGINE_GI_STACK)
                    stack[top++] = l <= r ? n.first + 1u : n.first;
                node = l <= r ? n.first : n.first + 1u;
                continue;
            }
        }
        if (top == 0)
            return found;
        node = stack[--top];
    }
    return found;
}
#endif

bool GiVisible(vec3 from, vec3 dir, float distance)
{
    GiHit hit;
    return !GiTrace(from, dir, distance, true, hit);
}

// A coarse level: the color of a patch, not of a texel (no noise).
vec4 GiTexture(uint entry, uint samplerIndex, vec2 uv)
{
    const uint slot   = pc.frame.textureTable.slot[entry];
    const int  levels = textureQueryLevels(sampler2D(uTextures[nonuniformEXT(slot)], uSamplers[nonuniformEXT(samplerIndex)]));
    return SampleTextureLod(slot, samplerIndex, uv, float(max(levels - 4, 0)));
}

void GiSurface(GiInstance inst, GiTriangle tri, vec2 bary, out vec3 albedo, out vec3 emissive)
{
    const vec3 w = vec3(1.0 - bary.x - bary.y, bary);
    emissive     = vec3(0.0);
    if ((inst.flags & ENGINE_GI_TERRAIN) != 0u) {
        vec3  sum   = vec3(0.0);
        float total = 0.0;
        for (uint i = 0u; i < 8u; ++i) {
            const float k = dot(w, vec3((uvec3(tri.ia, tri.ib, tri.ic) >> (4u * i)) & 15u));
            if (k <= 0.0)
                continue;
            const GiTerrainLayer layer = inst.layers.l[i];
            const vec3 color = layer.textures.x != 0xFFFFFFFFu ? GiTexture(layer.textures.x, SAMPLER_LINEAR_REPEAT, vec2(0.5)).rgb : vec3(1.0);
            sum   += k * color * layer.tint.rgb;
            total += k;
        }
        albedo = clamp(total > 0.0 ? sum / total : inst.layers.l[0].tint.rgb, 0.0, 1.0);
        return;
    }
    if (inst.card != 0xFFFFFFFFu) { // two cells of 2 x 2 texels side by side: color + glow, glow; the middle is their average
        const vec2 texel = vec2((inst.card % pc.scene.cardsPerRow) * 4u, (inst.card / pc.scene.cardsPerRow) * 2u) + 1.0;
        const vec2 size  = vec2(textureSize(sampler2D(uTextures[nonuniformEXT(pc.scene.cards)], uSamplers[SAMPLER_LINEAR_CLAMP]), 0));
        const vec4 both  = SampleTextureLod(pc.scene.cards, SAMPLER_LINEAR_CLAMP, texel / size, 0.0);
        const vec4 glow  = SampleTextureLod(pc.scene.cards, SAMPLER_LINEAR_CLAMP, (texel + vec2(2.0, 0.0)) / size, 0.0);
        emissive = glow.a > 0.0 ? max(glow.rgb / glow.a, vec3(0.0)) : vec3(0.0);
        albedo   = both.a > 0.0 ? clamp(both.rgb / both.a - emissive, 0.0, 1.0) : vec3(0.5);
        return;
    }
    const Material m  = pc.frame.materials.m[inst.material];
    const Vertex   a = pc.frame.vertices.v[tri.ia], b = pc.frame.vertices.v[tri.ib], c = pc.frame.vertices.v[tri.ic];
    const vec2     uv = w.x * vec2(a.uvX, a.uvY) + w.y * vec2(b.uvX, b.uvY) + w.z * vec2(c.uvX, c.uvY);
    albedo   = clamp(m.baseColorFactor.rgb * GiTexture(m.baseColorTexture, m.samplerIndex, uv).rgb, 0.0, 1.0);
    emissive = any(greaterThan(m.emissiveFactor.rgb, vec3(0.0))) ? m.emissiveFactor.rgb * GiTexture(m.emissiveTexture, m.samplerIndex, uv).rgb
                                                                 : vec3(0.0);
}

const float GI_PI = 3.14159265359;

// Irradiance of the lamps: one of them, chosen by how much it would give, with one shadow ray.
vec3 GiLamps(vec3 p, vec3 N, inout uint state)
{
    float total = 0.0, chosenWeight = 0.0;
    vec3  chosen = vec3(0.0), chosenDir = vec3(0.0);
    float chosenDistance = 0.0;
    for (uint i = 0u; i < pc.scene.lightCount; ++i) {
        const GpuLight light   = pc.scene.lights.l[i];
        const vec3     toLight = light.position - p;
        const float    d2      = dot(toLight, toLight);
        const vec3     L       = toLight * inversesqrt(max(d2, 1e-12));
        const float    NdotL   = dot(N, L);
        if (NdotL <= 0.0 || d2 >= light.range * light.range)
            continue;
        // Close to a lamp the inverse square grows without bounds: a hand's width is near enough for bounced light.
        const vec3  e = light.color * (DistanceAttenuation(max(d2, 0.01), light.range) * SpotAttenuation(-L, light) * NdotL);
        const float w = max(e.r, max(e.g, e.b));
        if (w <= 0.0)
            continue;
        total += w;
        if (GiRandom(state) * total < w) {
            chosen         = e;
            chosenWeight   = w;
            chosenDir      = L;
            chosenDistance = sqrt(d2);
        }
    }
    if (chosenWeight <= 0.0 || !GiVisible(p, chosenDir, max(chosenDistance - 0.02, 0.0)))
        return vec3(0.0);
    return chosen * (total / chosenWeight);
}

vec4 GiShadeRay(vec3 origin, vec3 dir, inout uint state)
{
    GiHit hit;
    if (!GiTrace(origin, dir, pc.maxDistance, false, hit))
        return vec4(SampleCube(pc.frame.ibl.y, SAMPLER_LINEAR_CLAMP, dir, 2.0).rgb * pc.frame.sky.y, pc.maxDistance);
    GiInstance inst = pc.scene.instances.i[hit.instance];
    const GiTriangle tri  = inst.triangles.t[hit.triangle];
    const vec3       n    = cross(tri.b - tri.a, tri.c - tri.a);
    vec3             N    = n.x * inst.toObject[0].xyz + n.y * inst.toObject[1].xyz + n.z * inst.toObject[2].xyz;
    N *= inversesqrt(max(dot(N, N), 1e-30));
    if (dot(N, dir) > 0.0) {
        if ((inst.flags & ENGINE_GI_DOUBLE_SIDED) == 0u)
            return vec4(0.0, 0.0, 0.0, -max(hit.t, 1e-3)); // the inside of something
        N = -N;
    }
    vec3 albedo, emissive;
    GiSurface(inst, tri, hit.bary, albedo, emissive);
    const vec3 p   = origin + dir * hit.t + N * max(0.005, hit.t * 1e-4);
    vec3       e   = vec3(0.0); // irradiance
    const vec3 L   = normalize(-pc.frame.sunDirection.xyz);
    const float NdotL = dot(N, L);
    if (NdotL > 0.0 && any(greaterThan(pc.frame.sunRadiance.rgb, vec3(0.0))) && GiVisible(p, L, pc.maxDistance))
        e += pc.frame.sunRadiance.rgb * NdotL;
    e += GiLamps(p, N, state);
    const GiLight before = GiGather(pc.volume, p, N, -dir);
    vec3 bounced = vec3(0.0);
    if (before.weight > 0.0)
        bounced = GiEvaluate(before, N) * before.weight / max(pc.volume.params.y, 1e-3); // strength counts once, on screen
    return vec4(min(emissive + albedo * (e / GI_PI + bounced), vec3(1000.0)), hit.t);
}

layout(local_size_x = 64) in;
void main()
{
    const uint group = gl_WorkGroupID.y * gl_NumWorkGroups.x + gl_WorkGroupID.x;
    if (group >= pc.probeCount)
        return;
    const uint ray    = gl_LocalInvocationID.x;
    const vec3 origin = GiProbePosition(pc.volume, GiCellOf(pc.volume, pc.slots.s[group]));
    uint       state  = GiHash(pc.seed ^ GiHash(group * ENGINE_GI_RAYS + ray));
    pc.rays.r[group * ENGINE_GI_RAYS + ray] = GiShadeRay(origin, GiRayDirection(ray, pc.seed), state);
}

#endif
