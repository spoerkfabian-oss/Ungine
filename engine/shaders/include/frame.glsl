#ifndef ENGINE_FRAME_GLSL
#define ENGINE_FRAME_GLSL
#include "engine_shared.h"
// Requires: #extension GL_EXT_buffer_reference : require
// Mirrors Engine::FrameUniforms (SceneRenderer.cpp).
#include "lights.glsl"
#include "scene_common.glsl"
#include "gi_common.glsl"

layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer FrameData {
    mat4  viewProj;
    mat4  view;
    mat4  proj;
    mat4  invViewProj;
    mat4  prevViewProj;       // last frame, without jitter (motion vectors)
    mat4  unjitteredViewProj; // this frame, without jitter
    vec4  cameraPosition;
    vec4  sunDirection; // xyz: direction the light travels
    vec4  sunRadiance;  // rgb: color * intensity
    vec4  sky;          // x: sky intensity, y: IBL intensity
    uvec4 ibl;          // x: irradiance cube, y: prefiltered cube, z: BRDF LUT, w: prefiltered mip count

    // Cascaded shadow maps (Engine::kMaxCascades; vec4 fields below hold one value per cascade)
    mat4  cascadeViewProj[ENGINE_MAX_CASCADES];
    vec4  cascadeSplits;  // view-space far distance per cascade
    vec4  cascadeTexel;   // world units per shadow texel, per cascade
    uvec4 shadowMaps;     // bindless texture2D slot per cascade
    vec4  shadowParams;   // x: cascade count (0 = shadows off), y: normal bias, z: PCF radius (texels), w: blend
    uvec4 shadowInfo;     // x: resolution, y: debug cascade tint
    vec4  softShadow;     // x: sun penumbra per unit of depth (0 = fixed PCF), y: sun max radius, z: local max radius (texels)
    vec4  cascadeDepth;   // world units of each cascade's depth range

    uvec4 aoInfo;         // x: AO texture slot (full resolution), y: enabled, z: view (1: without light, 2: only light, 3: only glow,
                          // 4: only bounced light), w: bounced light probes on

    // Clustered lights
    vec4          clusterParams; // x: slice scale, y: slice bias, zw: clusters per pixel (x, y)
    vec4          clusterDepth;  // x: near, y: far (view distance covered by the slices), z: far plane of a parallel
                                 // projection (0: perspective, infinitely far)
    uvec4         lightInfo;     // x: light count (0 = no punctual lights this frame)

    // Local light shadows (atlas)
    uvec4         localShadowInfo;   // x: atlas slot, y: atlas size (texels)
    vec4          localShadowParams; // x: normal bias (texels), y: PCF radius (texels)

    // GPU-driven culling
    uvec4 hizInfo;  // xy: level 0 size, z: level count (0 = no pyramid), w: debug view level

    // Temporal anti-aliasing
    vec4  taaInfo;  // xy: this frame's jitter (NDC), z: frame time (s), w: frame counter
    uvec4 decalInfo; // x: decal count (0 = no decals this frame)
    uvec4 ssrInfo;   // x: reflection texture slot (half resolution), y: enabled this frame
    vec4  ssrParams; // x: intensity, zw: 1 / output size
    // Fog (fog.glsl)
    vec4  fogColor;  // rgb: albedo of the height fog, w: density at the base height
    vec4  fogHeight; // x: base height, y: falloff, z: start distance, w: max opacity (analytic)
    vec4  fogLight;  // x: anisotropy, y: sun scale, z: ambient scale, w: punctual light scale
    uvec4 fogInfo;   // x: enabled, y: integrated volume slot, z: fog volume count, w: volumetric this frame
    vec4  fogGrid;   // x: grid depth (m), y: slices, zw: screen UV -> grid UV
    vec4  materialTime; // x: time (s), y: last frame's time (custom materials)
    vec4  background;   // rgb: plain color instead of the sky, w: used

    LightBuffer      lights;
    ClusterBuffer    clusters;
    ShadowViewBuffer shadowViews;
    VertexBuffer     vertices;  // geometry pool
    MaterialBuffer   materials; // geometry pool
    SubmeshBuffer    submeshes; // geometry pool
    InstanceBuffer   instances; // GPU scene
    JointMatrixBuffer jointMatrices; // per-instance skin palette
    DrawBuffer       draws;     // GPU scene
    HiZBuffer        hiz;
    TextureTable     textureTable; // material texture entry -> bindless slot
    JointMatrixBuffer prevJointMatrices; // last frame's skin palettes (GpuInstance.prevJointOffset)
    DecalBuffer        decals;
    DecalClusterBuffer decalClusters;
    FogVolumeBuffer    fogVolumes;
    MaterialParamBuffer materialParams; // GPU scene: custom material parameter blocks
    MorphDeltaBuffer   morphDeltas;      // geometry pool: (position, normal) delta pairs
    MorphWeightBuffer  morphWeights;     // per instance (GpuInstance.morphWeightOffset)
    MorphWeightBuffer  prevMorphWeights; // last frame's (GpuInstance.prevMorphWeightOffset)
    GiVolume           gi;               // bounced light, if aoInfo.w != 0
};

// --- Camera (perspective or parallel, see Engine::CameraData) ---

bool IsParallel(FrameData frame)
{
    return frame.clusterDepth.z > 0.0;
}

// View distance of a depth buffer value (reverse-Z: hyperbolic and infinitely far, or linear).
float ViewDistanceOf(FrameData frame, float depth)
{
    return IsParallel(frame) ? frame.clusterDepth.z - depth * (frame.clusterDepth.z - frame.clusterDepth.x)
                             : frame.clusterDepth.x / max(depth, 1.0e-7);
}

vec3 CameraForward(FrameData frame)
{
    return -vec3(frame.view[0][2], frame.view[1][2], frame.view[2][2]);
}

// Where the view ray through a world point starts: the eye, or its foot on the camera plane.
vec3 ViewRayOrigin(FrameData frame, vec3 worldPos)
{
    if (!IsParallel(frame))
        return frame.cameraPosition.xyz;
    const vec3 forward = CameraForward(frame);
    return worldPos - forward * dot(worldPos - frame.cameraPosition.xyz, forward);
}

// From a surface towards the viewer (not normalized for a perspective camera).
vec3 ToViewer(FrameData frame, vec3 worldPos)
{
    return IsParallel(frame) ? -CameraForward(frame) : frame.cameraPosition.xyz - worldPos;
}

#endif
