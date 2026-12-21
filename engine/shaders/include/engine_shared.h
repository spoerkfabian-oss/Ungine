#ifndef ENGINE_SHARED_H
#define ENGINE_SHARED_H
// Constants shared by the C++ renderer and the GLSL shaders: the single source of both. Included
// by C++ (engine/shaders/include is an include directory of the Engine target) and by GLSL (build
// time glslc, runtime material / hot reload compilation through the shader sources). Plain
// #defines with literals valid in both languages only: no casts, no C++ or GLSL-only syntax.

// Clustered lights and decals (SceneRenderer.h, lights.glsl).
#define ENGINE_CLUSTER_GRID_X     16u
#define ENGINE_CLUSTER_GRID_Y     9u
#define ENGINE_CLUSTER_GRID_Z     24u  // logarithmic depth slices
#define ENGINE_CLUSTER_MAX_LIGHTS 256u // per cluster; longer lists are truncated
#define ENGINE_CLUSTER_MAX_DECALS 32u  // per cluster, in sort order

// Volumetric fog froxels (SceneRenderer.h, fog.glsl).
#define ENGINE_FOG_TILE_SIZE 16u // froxel width / height in pixels

// Cascaded shadow maps (ShadowCascades.h, frame.glsl).
#define ENGINE_MAX_CASCADES 4u

// GPU-driven culling (GpuCulling, gpu_cull.comp, scatter.comp). Group sizes stay unsuffixed:
// they are used in layout(local_size_x = ...) qualifiers.
#define ENGINE_CULL_GROUP_SIZE    64
#define ENGINE_SCATTER_GROUP_SIZE 64
#define ENGINE_CULL_STAT_COUNT    10u

// Culling view flags (GpuCulling.h kCullView*, gpu_cull.comp VIEW_*).
#define ENGINE_CULL_VIEW_SHADOW           1u
#define ENGINE_CULL_VIEW_CAMERA_EARLY     2u
#define ENGINE_CULL_VIEW_CAMERA_LATE      4u
#define ENGINE_CULL_VIEW_OCCLUSION        8u
#define ENGINE_CULL_VIEW_SPHERE           16u
#define ENGINE_CULL_VIEW_SHADOW_OCCLUSION 32u

// Visible list entry: draw record (22 bits) | LOD << 22 | cross-fade << 24 | fading in << 31
// (GpuScene.h kVisible*, scene_common.glsl VISIBLE_*).
#define ENGINE_VISIBLE_RECORD_MASK 0x003FFFFFu
#define ENGINE_VISIBLE_LOD_SHIFT   22u
#define ENGINE_VISIBLE_FADE_SHIFT  24u
#define ENGINE_VISIBLE_FADE_IN     0x80000000u

// Instance flags (GpuScene.h kInstance*, scene_common.glsl INSTANCE_*).
#define ENGINE_INSTANCE_MIRRORED          1u
#define ENGINE_INSTANCE_SKINNED           2u
#define ENGINE_INSTANCE_SKIN_BOUNDS_VALID 4u

// Material flags of a submesh (Model.h kMaterial*, scene_common.glsl MATERIAL_*).
#define ENGINE_MATERIAL_ALPHA_MASK   1u
#define ENGINE_MATERIAL_DOUBLE_SIDED 2u
#define ENGINE_MATERIAL_ALPHA_BLEND  4u

// Batch buckets (GpuScene.h, gpu_cull.comp).
#define ENGINE_CAMERA_BUCKET_BLEND 4u          // alpha-blended: no indirect command
#define ENGINE_BUCKET_NONE         0xFFFFFFFFu // casts no shadow
#define ENGINE_DRAW_FREE           0xFFFFFFFFu // free draw record slot

#endif
