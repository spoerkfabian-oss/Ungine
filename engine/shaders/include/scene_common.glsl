#ifndef ENGINE_SCENE_COMMON_GLSL
#define ENGINE_SCENE_COMMON_GLSL
#include "engine_shared.h"
// Requires: #extension GL_EXT_buffer_reference : require
// Geometry pool and GPU scene records. Mirrors Engine::Vertex, GpuMaterial, GpuSubmesh (Model.h)
// and GpuInstance, GpuDraw, GpuBatch (GpuScene.h).

struct Vertex {
    vec3  position;
    float uvX;
    vec3  normal;
    float uvY;
    vec4  tangent; // w = bitangent sign; w == 0: no tangent, derive the frame in the shader
    uvec4 joints;
    vec4  weights;
};

struct Material {
    vec4  baseColorFactor;
    vec4  emissiveFactor;
    float metallic;
    float roughness;
    float alphaCutoff;
    uint  flags;
    uint  baseColorTexture; // texture table entries
    uint  normalTexture;
    uint  metallicRoughnessTexture;
    uint  emissiveTexture;
    uint  occlusionTexture;
    uint  samplerIndex;
    float normalScale;
    float occlusionStrength;
};

// Material texture fields are texture table entries; the table maps them to bindless slots.
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer TextureTable {
    uint slot[];
};

#define MATERIAL_ALPHA_MASK   ENGINE_MATERIAL_ALPHA_MASK
#define MATERIAL_DOUBLE_SIDED ENGINE_MATERIAL_DOUBLE_SIDED
#define MATERIAL_ALPHA_BLEND  ENGINE_MATERIAL_ALPHA_BLEND

// One submesh of a model; offsets are absolute pool indices.
struct GpuSubmesh {
    uint  firstIndex; // LOD 0
    uint  indexCount;
    int   vertexOffset;
    uint  material;
    vec3  boundsMin; // object space
    uint  flags;     // material flags
    vec3  boundsMax;
    uint  lodCount;
    uvec4 lodFirstIndex; // per LOD (up to 4), absolute
    uvec4 lodIndexCount;
    vec4  lodError;      // object-space deviation from LOD 0
    uvec4 morph;         // x: first delta, y: target count (0: none), z: first vertex of the mesh, w: vertex count
    uvec4 lodFirstCluster; // per LOD, absolute
    uvec4 lodClusterCount; // 0: drawn as a whole
};

// Up to 128 consecutive triangles of a submesh LOD (Engine::MeshCluster).
struct GpuCluster {
    vec3 center; // object-space box
    uint triangles; // first triangle of its LOD << 7 | (count - 1)
    vec3 extent;
    uint cone; // snorm8: axis xyz, cutoff (127: never back-facing as a whole)
};

// One MeshRenderer entity.
struct GpuInstance {
    mat4 model;
    vec4 normal0; // inverse-transpose of the upper 3x3 (columns)
    vec4 normal1;
    vec4 normal2;
    uint entityId;  // entity slot index + 1 (picking)
    uint flags;     // INSTANCE_MIRRORED
    uint firstDraw;
    uint drawCount;
    uint jointOffset;
    uint jointCount;
    uint prevJointOffset; // last frame's palette (FrameData.prevJointMatrices), ~0u: none
    uint morphWeightOffset; // FrameData.morphWeights, ~0u: no morph targets
    vec4 skinnedBoundsMin;
    vec4 skinnedBoundsMax;
    mat4 prevModel; // last frame's model matrix (motion vectors)
    uint prevMorphWeightOffset; // FrameData.prevMorphWeights, ~0u: none
    uint morphWeightCount;
    uint pad2;
    uint pad3;
};
#define INSTANCE_MIRRORED ENGINE_INSTANCE_MIRRORED
#define INSTANCE_SKINNED  ENGINE_INSTANCE_SKINNED
#define INSTANCE_SKIN_BOUNDS_VALID ENGINE_INSTANCE_SKIN_BOUNDS_VALID

// Instance x submesh: the unit of culling. instance == ~0u: free slot.
struct GpuDraw {
    uint instance;
    uint submesh;
    uint batch;
    uint params; // custom material: parameter block (vec4 index into FrameData.materialParams)
};
#define DRAW_FREE ENGINE_DRAW_FREE

// Draws of one submesh with the same winding: one indirect command with instanceCount = number
// of visible draws. instanceBase: offset of its slice in a view's visible list.
struct GpuBatch {
    uint indexCount;
    uint firstIndex;
    int  vertexOffset;
    uint instanceBase;
    uint  cameraBucket; // bit 0: double-sided (no culling), bit 1: mirrored (clockwise front faces);
                        // 4: alpha-blended; 5 + 2 * material slot + mirrored: custom material
    uint  shadowBucket; // 1: alpha-masked; 2 + material slot: custom material; ~0: casts no shadow
    float displacement; // custom material: world position offset bound (culling boxes grow by it)
    uint  material;     // custom material slot + 1 (0: the model's material)
};
#define BUCKET_NONE ENGINE_BUCKET_NONE

layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer VertexBuffer   { Vertex      v[]; };
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer MaterialBuffer { Material    m[]; };
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer SubmeshBuffer  { GpuSubmesh  s[]; };
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer MeshClusterBuffer  { GpuCluster  c[]; };
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer InstanceBuffer { GpuInstance i[]; };
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer JointMatrixBuffer { mat4 m[]; };
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer DrawBuffer     { GpuDraw     d[]; };
// Parameter blocks of custom (node graph) materials, one vec4 per slot (material_common.glsl).
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer MaterialParamBuffer { vec4 v[]; };
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer MorphDeltaBuffer { vec4 d[]; };
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer MorphWeightBuffer { float w[]; };
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer BatchBuffer    { GpuBatch    b[]; };
// Draw record per drawn instance (indexed by gl_InstanceIndex: firstInstance selects the slice).
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer VisibleBuffer   { uint        v[]; };

// Visible list entries: draw record (22 bits: the culling dispatch covers at most 4M records)
// | LOD << 22 | cross-fade amount (7 bits) << 24 | fading in << 31. The LOD picks the batch; the
// shaders use LOD + fade for dithering (LodFadeDiscard) and the LOD debug view.
#define VISIBLE_RECORD_MASK ENGINE_VISIBLE_RECORD_MASK
#define VISIBLE_LOD_SHIFT   ENGINE_VISIBLE_LOD_SHIFT
#define VISIBLE_FADE_SHIFT  ENGINE_VISIBLE_FADE_SHIFT
#define VISIBLE_FADE_IN     ENGINE_VISIBLE_FADE_IN

// LOD whose object-space error, seen from the camera, stays below the pixel threshold, and the
// cross-fade towards the next coarser level (0..127) inside the last LOD_FADE_BAND of the distance
// range. lodCamera: xyz camera position, w: pixels per unit of error at distance 1 (0: always
// LOD 0). Mirrors Engine::SelectLod (GpuScene.cpp).
#define LOD_FADE_BAND 0.2
uvec2 SelectLod(GpuSubmesh sm, vec3 center, vec3 extent, float scale, vec4 lodCamera, uint forced)
{
    if (sm.lodCount <= 1u)
        return uvec2(0u);
    if (forced > 0u)
        return uvec2(min(forced - 1u, sm.lodCount - 1u), 0u);
    if (lodCamera.w <= 0.0)
        return uvec2(0u);
    const float distance = length(lodCamera.xyz - center) - length(extent);
    if (distance <= 0.0)
        return uvec2(0u);
    uint lod = 0u;
    for (uint l = 1u; l < sm.lodCount; ++l)
        if (sm.lodError[l] * scale * lodCamera.w <= distance)
            lod = l;
    uint fade = 0u;
    if (lod + 1u < sm.lodCount) {
        const float next = sm.lodError[lod + 1u] * scale * lodCamera.w; // distance where lod + 1 takes over
        const float t    = (distance / next - (1.0 - LOD_FADE_BAND)) / LOD_FADE_BAND;
        fade = t > 0.0 ? min(uint(t * 128.0), 127u) : 0u;
    }
    return uvec2(lod, fade);
}
// Hi-Z pyramid (min depth, reverse-Z = farthest occluder), all levels packed one after another.
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer HiZBuffer       { float       d[]; };

mat3 NormalMatrix(GpuInstance inst)
{
    return mat3(inst.normal0.xyz, inst.normal1.xyz, inst.normal2.xyz);
}

// Level sizes: level 0 = ceil(depth / 2), then halved (rounded up) down to 1 x 1.
uvec2 HiZLevelSize(uvec2 size0, uint level)
{
    uvec2 s = size0;
    for (uint i = 0u; i < level; ++i)
        s = max((s + 1u) / 2u, uvec2(1u));
    return s;
}

uint HiZLevelOffset(uvec2 size0, uint level)
{
    uint  offset = 0u;
    uvec2 s      = size0;
    for (uint i = 0u; i < level; ++i) {
        offset += s.x * s.y;
        s = max((s + 1u) / 2u, uvec2(1u));
    }
    return offset;
}

#endif
