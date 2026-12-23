#ifndef ENGINE_CULL_COMMON_GLSL
#define ENGINE_CULL_COMMON_GLSL
#include "scene_common.glsl"
// Shared by gpu_cull.comp and cluster_cull.comp (mirrors GpuCulling.h): views, buffers, frustum and
// Hi-Z tests. Requires: #extension GL_EXT_buffer_reference : require

#define VIEW_SHADOW       ENGINE_CULL_VIEW_SHADOW // commands grouped by shadowBucket (else cameraBucket)
#define VIEW_CAMERA_EARLY ENGINE_CULL_VIEW_CAMERA_EARLY
#define VIEW_CAMERA_LATE  ENGINE_CULL_VIEW_CAMERA_LATE
#define VIEW_OCCLUSION    ENGINE_CULL_VIEW_OCCLUSION // camera views: two-phase occlusion culling
#define VIEW_SPHERE       ENGINE_CULL_VIEW_SPHERE // local light: also test the range sphere
#define VIEW_SHADOW_OCCLUSION ENGINE_CULL_VIEW_SHADOW_OCCLUSION // sun cascade culled in the late phase: casters whose
                                  // shadow volume (box extruded along sphere.xyz by sphere.w) is behind the camera Hi-Z

#define VIEW_CASCADE_EARLY ENGINE_CULL_VIEW_CASCADE_EARLY
#define VIEW_CASCADE_LATE  ENGINE_CULL_VIEW_CASCADE_LATE

#define STAT_TESTED    ENGINE_CULL_STAT_TESTED // counters: engine_shared.h
#define STAT_FRUSTUM   ENGINE_CULL_STAT_FRUSTUM
#define STAT_OCCLUDED  ENGINE_CULL_STAT_OCCLUDED
#define STAT_EARLY     ENGINE_CULL_STAT_EARLY
#define STAT_LATE      ENGINE_CULL_STAT_LATE
#define STAT_SHADOW    ENGINE_CULL_STAT_SHADOW
#define STAT_COMMANDS  ENGINE_CULL_STAT_COMMANDS
#define STAT_TRIANGLES ENGINE_CULL_STAT_TRIANGLES
#define STAT_LOD       ENGINE_CULL_STAT_LOD
#define STAT_SHADOW_OCCLUDED ENGINE_CULL_STAT_SHADOW_OCCLUDED
#define STAT_CASCADE_HIDDEN ENGINE_CULL_STAT_CASCADE_HIDDEN
#define STAT_CLUSTERS  ENGINE_CULL_STAT_CLUSTERS
#define STAT_CLUSTERS_DRAWN ENGINE_CULL_STAT_CLUSTERS_DRAWN
#define STAT_COUNT     ENGINE_CULL_STAT_COUNT

#define CAMERA_BUCKET_BLEND ENGINE_CAMERA_BUCKET_BLEND // alpha-blended: no indirect command (sorted CPU pass)

struct CullView {
    mat4 viewProj;
    vec4 planes[6]; // dot(xyz, p) + w >= 0 inside
    vec4 sphere;    // VIEW_SPHERE: center, radius
    uint listBase;
    uint counterBase;
    uint commandBase; // bucket b starts at commandBase + bucketOffsets[b] (camera; shadow: + shadowBucketBase)
    uint flags;
};

struct DrawCommand { // VkDrawIndexedIndirectCommand
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int  vertexOffset;
    uint firstInstance;
};

layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer ViewBuffer { CullView v[]; };
layout(buffer_reference, std430, buffer_reference_align = 4) buffer UintBuffer { uint u[]; };
layout(buffer_reference, std430, buffer_reference_align = 4) writeonly buffer CommandBuffer { DrawCommand c[]; };

// Up to ENGINE_CLUSTER_GROUP_SIZE clusters of one draw in one view: one workgroup of cluster_cull.comp.
struct ClusterItem {
    uint view;    // | ENGINE_CLUSTER_RECHECK
    uint slot;    // visible list entry of the draw = firstInstance of its commands
    uint cluster; // first, absolute
    uint count;
};
layout(buffer_reference, std430, buffer_reference_align = 16) buffer ClusterItemBuffer { ClusterItem i[]; };
#define CLUSTER_COUNTS (2u * ENGINE_CLUSTER_CAMERA_BUCKETS)

layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer CullData {
    ViewBuffer     views;
    DrawBuffer     draws;
    InstanceBuffer instances;
    SubmeshBuffer  submeshes;
    BatchBuffer    batches;
    UintBuffer     counters;   // per view: visible draws per batch
    UintBuffer     visible;    // per view: draw records grouped by batch
    UintBuffer     visibility; // per draw record: visible after the last late pass
    UintBuffer     drawCounts; // per view: commands per bucket (bucketStride)
    CommandBuffer  commands;
    HiZBuffer      hiz;
    UintBuffer     stats;
    uint  drawCount;
    uint  batchCount;
    uint  batchCapacity;
    uint  bucketStride; // draw count slots per view
    uvec4 hizInfo;   // xy: level 0 size, z: level count
    uvec4 depthSize; // xy: depth target size (pixels)
    vec4  lodCamera; // xyz: camera position, w: pixels per unit of error at distance 1 / threshold
    uvec4 lodInfo;   // x: forced LOD + 1 (0: by distance)
    vec4  shadowRegionMin; // VIEW_SHADOW_OCCLUSION: camera frustum up to the shadow distance (world box)
    vec4  shadowRegionMax;
    UintBuffer bucketOffsets;   // camera buckets, then shadow buckets: first command of the bucket
    uint       shadowBucketBase; // index of shadow bucket 0 in bucketOffsets
    uint       pad;
    HiZBuffer  cascadeHiz;        // one pyramid per cascade, cascadeHizInfo.w floats apart
    UintBuffer cascadeVisibility; // per draw record: bit c = visible from the light after cascade c's last late pass
    uvec4      cascadeHizInfo;    // xy: level 0 size (texels of 4 x 4 pixels), z: level count, w: stride
    uvec4      cascadeSize;       // xy: cascade size (pixels)
    // Clusters (cluster_cull.comp)
    MeshClusterBuffer clusters;
    ClusterItemBuffer clusterItems;    // clusterInfo.x per pass
    CommandBuffer     clusterCommands; // clusterInfo.z per view
    UintBuffer        clusterCounts;   // per view CLUSTER_COUNTS: commands per bucket, then reserved commands
    UintBuffer        clusterArgs;     // per pass: VkDispatchIndirectCommand, reserved items
    HiZBuffer         hizEarly;        // the pyramid built before this frame (early camera pass)
    uvec4 clusterInfo;           // x: items per pass, y: first visible list entry of the items, z: commands per view
    uvec4 clusterCameraFirst;    // per camera bucket: first command in the view's range
    uvec4 clusterCameraCapacity;
    uvec4 clusterShadow;         // shadow buckets: x, y first command, z, w capacity
    uvec4 hizEarlyInfo;          // xy: level 0 size, z: level count (0: none)
    uvec4 hizEarlySize;          // xy: its depth target (pixels)
    mat4  hizEarlyViewProj;
    vec4  clusterCamera;         // xyz: position of the culling camera, w: 0 no cone test
};

layout(push_constant) uniform CullPush {
    CullData data;
    uint     phase;
    uint     firstView;
} pc;

bool InFrustum(CullView view, vec3 center, vec3 extent)
{
    for (int i = 0; i < 6; ++i) {
        const vec4 p = view.planes[i];
        if (dot(p.xyz, center) + p.w + dot(abs(p.xyz), extent) < 0.0)
            return false;
    }
    if ((view.flags & VIEW_SPHERE) != 0u) {
        const vec3 closest = clamp(view.sphere.xyz, center - extent, center + extent);
        const vec3 d       = closest - view.sphere.xyz;
        if (dot(d, d) > view.sphere.w * view.sphere.w)
            return false;
    }
    return true;
}

// A Hi-Z pyramid: level l at HiZLevelOffset(info.xy, l) after `base`, its texels cover
// 2^(shift + l) pixels of a `pixels` large depth target.
struct Pyramid {
    HiZBuffer hiz;
    uint      base;
    uvec3     info; // xy: level 0 size, z: level count
    uvec2     pixels;
    uint      shift;
    bool      flipY; // the viewport flips Y (NDC +Y is the top row)
};

float HiZ(Pyramid p, uvec2 texel, uint base, uvec2 size)
{
    texel = min(texel, max(size, uvec2(1u)) - 1u);
    return p.hiz.d[base + texel.y * size.x + texel.x];
}

// True if the box lies entirely behind the farthest depth (reverse-Z: smallest value) of the
// Hi-Z texels covering its screen rectangle.
bool Occluded(Pyramid pyramid, mat4 mvp, vec3 bmin, vec3 bmax)
{
    if (pyramid.info.z == 0u)
        return false;
    vec2       lo      = vec2(1.0e30);
    vec2       hi      = vec2(-1.0e30);
    float      nearest = 0.0;
    for (uint i = 0u; i < 8u; ++i) {
        const vec3 p    = vec3((i & 1u) != 0u ? bmax.x : bmin.x, (i & 2u) != 0u ? bmax.y : bmin.y,
                               (i & 4u) != 0u ? bmax.z : bmin.z);
        const vec4 clip = mvp * vec4(p, 1.0);
        if (clip.w <= 1.0e-5)
            return false; // reaches behind the camera: keep
        const vec3 ndc = clip.xyz / clip.w;
        lo      = min(lo, ndc.xy);
        hi      = max(hi, ndc.xy);
        nearest = max(nearest, ndc.z);
    }
    lo = clamp(lo, vec2(-1.0), vec2(1.0));
    hi = clamp(hi, vec2(-1.0), vec2(1.0));

    // NDC -> depth pixels.
    const vec2  size = vec2(pyramid.pixels);
    const uvec2 last = pyramid.pixels - 1u;
    const vec2  rows = pyramid.flipY ? vec2(0.5 - hi.y * 0.5, 0.5 - lo.y * 0.5) : vec2(0.5 + lo.y * 0.5, 0.5 + hi.y * 0.5);
    const uvec2 p0   = min(uvec2(vec2(lo.x * 0.5 + 0.5, rows.x) * size), last);
    const uvec2 p1   = min(uvec2(vec2(hi.x * 0.5 + 0.5, rows.y) * size), last);

    // Level whose texels cover the rectangle with at most 2 x 2 texels.
    uint level = 0u;
    while (level + 1u < pyramid.info.z) {
        const uvec2 span = (p1 >> (level + pyramid.shift)) - (p0 >> (level + pyramid.shift));
        if (span.x <= 1u && span.y <= 1u)
            break;
        ++level;
    }
    const uvec2 t0    = p0 >> (level + pyramid.shift);
    const uvec2 t1    = p1 >> (level + pyramid.shift);
    const uvec2 lsize = HiZLevelSize(pyramid.info.xy, level);
    const uint  base  = pyramid.base + HiZLevelOffset(pyramid.info.xy, level);
    const float farthest = min(min(HiZ(pyramid, t0, base, lsize), HiZ(pyramid, uvec2(t1.x, t0.y), base, lsize)),
                               min(HiZ(pyramid, uvec2(t0.x, t1.y), base, lsize), HiZ(pyramid, t1, base, lsize)));
    return nearest < farthest;
}

Pyramid CameraPyramid()
{
    return Pyramid(pc.data.hiz, 0u, pc.data.hizInfo.xyz, pc.data.depthSize.xy, 1u, true);
}

// The camera Hi-Z of the last frame that built one, with the camera it was built from.
Pyramid EarlyPyramid()
{
    return Pyramid(pc.data.hizEarly, 0u, pc.data.hizEarlyInfo.xyz, pc.data.hizEarlySize.xy, 1u, true);
}

Pyramid CascadePyramid(uint cascade)
{
    return Pyramid(pc.data.cascadeHiz, cascade * pc.data.cascadeHizInfo.w, pc.data.cascadeHizInfo.xyz,
                   pc.data.cascadeSize.xy, 2u, false); // shadow maps are rendered without the flip
}

#endif
