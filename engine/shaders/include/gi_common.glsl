#ifndef ENGINE_GI_COMMON_GLSL
#define ENGINE_GI_COMMON_GLSL
// Bounced light: a grid of probes in world space. Every probe knows the light arriving from all sides
// (two bands of spherical harmonics) and how far it can see (octahedral map of mean distance and its
// square), so that light does not leak through walls. Mirrors GiRenderer.cpp.
// Requires: GL_EXT_buffer_reference.
#include "engine_shared.h"

struct GiProbe {
    vec4 l0; // rgb: mean radiance, w: updates so far (0: nothing known)
    vec4 lx; // rgb: mean of radiance * direction.x, w: cell key (uint bits)
    vec4 ly; // w: share of rays that met the back of a surface (inside a wall)
    vec4 lz;
    uint distances[ENGINE_GI_RAYS]; // unorm16 x 2: mean distance, mean square, relative to GiVolume.params.x
};
layout(buffer_reference, std430, buffer_reference_align = 16) buffer GiProbeBuffer { GiProbe p[]; };

layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer GiVolume {
    vec4  origin;  // xyz: world position of cell 0, w: distance between probes
    ivec4 anchor;  // xyz: first cell of the grid
    ivec4 dims;    // xyz: probes per axis
    vec4  params;  // x: longest stored distance, y: strength
    GiProbeBuffer probes;
};

uint GiCellKey(ivec3 cell)
{
    const uvec3 c = uvec3(cell) & 1023u;
    return 0x80000000u | c.x | (c.y << 10) | (c.z << 20);
}

// The grid wraps around: a cell keeps its slot while the grid follows the camera.
uint GiSlot(GiVolume v, ivec3 cell)
{
    const ivec3 d = v.dims.xyz;
    const ivec3 m = ((cell % d) + d) % d;
    return uint(m.x + d.x * (m.y + d.y * m.z));
}

ivec3 GiCellOf(GiVolume v, uint slot)
{
    const ivec3 d = v.dims.xyz;
    const int   s = int(slot);
    const ivec3 m = ivec3(s % d.x, (s / d.x) % d.y, s / (d.x * d.y));
    const ivec3 a = ((v.anchor.xyz % d) + d) % d;
    return v.anchor.xyz + ((m - a + d) % d);
}

vec3 GiProbePosition(GiVolume v, ivec3 cell) { return v.origin.xyz + vec3(cell) * v.origin.w; }

vec2 GiOctEncode(vec3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    return n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
}

vec3 GiOctDecode(vec2 e)
{
    vec3        n = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    const float t = max(-n.z, 0.0);
    n.xy += vec2(n.x >= 0.0 ? -t : t, n.y >= 0.0 ? -t : t);
    return normalize(n);
}

vec2 GiDistanceTexel(GiVolume v, uint slot, ivec2 t)
{
    const int n = ENGINE_GI_DISTANCE_MAP;
    if (t.x < 0 || t.x >= n) // beyond an edge the map continues mirrored
        t = ivec2(t.x < 0 ? -1 - t.x : 2 * n - 1 - t.x, n - 1 - t.y);
    if (t.y < 0 || t.y >= n)
        t = ivec2(n - 1 - t.x, t.y < 0 ? -1 - t.y : 2 * n - 1 - t.y);
    return unpackUnorm2x16(v.probes.p[slot].distances[t.y * n + t.x]);
}

vec2 GiDistances(GiVolume v, uint slot, vec3 dir)
{
    const vec2  p = (GiOctEncode(dir) * 0.5 + 0.5) * float(ENGINE_GI_DISTANCE_MAP) - 0.5;
    const ivec2 b = ivec2(floor(p));
    const vec2  f = p - vec2(b);
    return mix(mix(GiDistanceTexel(v, slot, b), GiDistanceTexel(v, slot, b + ivec2(1, 0)), f.x),
               mix(GiDistanceTexel(v, slot, b + ivec2(0, 1)), GiDistanceTexel(v, slot, b + ivec2(1, 1)), f.x), f.y);
}

struct GiLight {
    vec3  l0, lx, ly, lz;
    float weight; // 0: no probe nearby; towards the edge of the grid it fades out
};

// Irradiance / pi from two bands, never negative (Geomerics' non-linear reconstruction).
vec3 GiEvaluate(GiLight g, vec3 n)
{
    vec3 e;
    for (int i = 0; i < 3; ++i) {
        const vec3  r1 = vec3(g.lx[i], g.ly[i], g.lz[i]);
        const float r0 = max(g.l0[i], 1e-6), len = length(r1), k = min(len / r0, 1.0);
        const float q  = clamp(0.5 * (1.0 + (len > 1e-8 ? dot(r1, n) / len : 0.0)), 0.0, 1.0);
        const float p = 1.0 + 2.0 * k, a = (1.0 - k) / (1.0 + k);
        e[i] = r0 * (a + (1.0 - a) * (p + 1.0) * pow(q, p));
    }
    return e;
}

// The eight probes around a surface point. viewer: direction to the viewer (or back along a ray).
GiLight GiGather(GiVolume v, vec3 position, vec3 N, vec3 viewer)
{
    GiLight     g       = GiLight(vec3(0.0), vec3(0.0), vec3(0.0), vec3(0.0), 0.0);
    const float spacing = v.origin.w;
    const vec3  p       = position + (N * 0.1 + viewer * 0.15) * spacing; // off the surface: less self-shadowing
    const vec3  grid    = (p - v.origin.xyz) / spacing;
    const ivec3 base    = ivec3(floor(grid));
    const vec3  f       = grid - vec3(base);
    const vec3  edge    = min(grid - vec3(v.anchor.xyz), vec3(v.anchor.xyz + v.dims.xyz - 1) - grid);
    const float fade    = clamp(min(edge.x, min(edge.y, edge.z)) + 1.0, 0.0, 1.0);
    if (fade <= 0.0)
        return g;
    float total = 0.0;
    for (int i = 0; i < 8; ++i) {
        const ivec3 o    = ivec3(i & 1, (i >> 1) & 1, i >> 2);
        const ivec3 cell = base + o;
        if (any(lessThan(cell, v.anchor.xyz)) || any(greaterThanEqual(cell, v.anchor.xyz + v.dims.xyz)))
            continue;
        const uint slot = GiSlot(v, cell);
        const vec4 l0   = v.probes.p[slot].l0;
        const vec4 lx   = v.probes.p[slot].lx;
        const vec4 ly   = v.probes.p[slot].ly;
        if (l0.w < 1.0 || floatBitsToUint(lx.w) != GiCellKey(cell) || ly.w > 0.25)
            continue;
        const vec3  probe   = GiProbePosition(v, cell);
        const vec3  facing  = normalize(probe - position + N * 1e-4);
        float       w       = pow(dot(facing, N) * 0.5 + 0.5, 2.0) + 0.05;
        const vec3  toPoint = p - probe;
        const float dist    = length(toPoint);
        if (dist > 1e-4) {
            const vec2  m      = GiDistances(v, slot, toPoint / dist) * vec2(v.params.x, v.params.x * v.params.x);
            const float behind = dist - m.x;
            if (behind > 0.0) { // something may stand between: how likely is a free view (Chebyshev)
                const float variance = max(m.y - m.x * m.x, 1e-4 * spacing * spacing);
                const float free     = variance / (variance + behind * behind);
                w *= max(free * free * free, 0.0);
            }
        }
        w = max(w, 1e-5);
        if (w < 0.2)
            w *= w * w / 0.04;
        const vec3 t = mix(1.0 - f, f, vec3(o));
        w *= max(t.x, 1e-3) * max(t.y, 1e-3) * max(t.z, 1e-3);
        g.l0 += l0.rgb * w;
        g.lx += lx.rgb * w;
        g.ly += ly.rgb * w;
        g.lz += v.probes.p[slot].lz.rgb * w;
        total += w;
    }
    if (total <= 0.0)
        return g;
    const float s = v.params.y / total;
    g.l0 *= s, g.lx *= s, g.ly *= s, g.lz *= s;
    g.weight = fade;
    return g;
}

// --- Updating probes ---

layout(buffer_reference, std430, buffer_reference_align = 16) buffer GiRayBuffer { vec4 r[]; }; // radiance, distance (< 0: back face)
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer GiSlotBuffer { uint s[]; };

uint GiHash(uint x)
{
    x = x * 747796405u + 2891336453u;
    x = ((x >> ((x >> 28u) + 4u)) ^ x) * 277803737u;
    return (x >> 22u) ^ x;
}
float GiRandom(inout uint state)
{
    state = GiHash(state);
    return float(state >> 8) * (1.0 / 16777216.0);
}

// Evenly spread directions, turned differently for every update.
vec3 GiRayDirection(uint ray, uint seed)
{
    const float z   = 1.0 - (2.0 * float(ray) + 1.0) / float(ENGINE_GI_RAYS);
    const float phi = float(ray) * 2.39996322973;
    const float r   = sqrt(max(1.0 - z * z, 0.0));
    const vec3  d   = vec3(r * cos(phi), r * sin(phi), z);
    uint        s   = GiHash(seed);
    const float u = GiRandom(s), a = GiRandom(s) * 6.28318530718, b = GiRandom(s) * 6.28318530718;
    const vec4  q = vec4(sqrt(1.0 - u) * sin(a), sqrt(1.0 - u) * cos(a), sqrt(u) * sin(b), sqrt(u) * cos(b)); // uniform rotation
    return normalize(d + 2.0 * cross(q.xyz, cross(q.xyz, d) + q.w * d));
}

#endif
