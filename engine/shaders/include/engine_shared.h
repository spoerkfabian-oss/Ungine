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

// Clustered light / decal assignment (SceneRenderer.cpp, light_cull.comp): one thread per cluster.
// Unsuffixed like every group size: it is used in a layout(local_size_x = ...) qualifier.
#define ENGINE_LIGHT_CULL_GROUP_SIZE 128

// GPU-driven culling (GpuCulling, gpu_cull.comp, scatter.comp). Group sizes stay unsuffixed:
// they are used in layout(local_size_x = ...) qualifiers.
#define ENGINE_CULL_GROUP_SIZE    64
#define ENGINE_SCATTER_GROUP_SIZE 64

// Culling counters: indices into the stats buffer (GpuCulling.h GpuCullStats, gpu_cull.comp STAT_*).
#define ENGINE_CULL_STAT_TESTED          0u // camera: draw records tested
#define ENGINE_CULL_STAT_FRUSTUM         1u // camera: outside the frustum
#define ENGINE_CULL_STAT_OCCLUDED        2u // camera: behind the Hi-Z
#define ENGINE_CULL_STAT_EARLY           3u // camera: drawn by the early pass
#define ENGINE_CULL_STAT_LATE            4u // camera: drawn by the late pass
#define ENGINE_CULL_STAT_SHADOW          5u // shadow views: draws emitted
#define ENGINE_CULL_STAT_COMMANDS        6u // indirect commands, all views
#define ENGINE_CULL_STAT_TRIANGLES       7u // camera triangles
#define ENGINE_CULL_STAT_LOD             8u // camera: draws emitted with a LOD > 0
#define ENGINE_CULL_STAT_SHADOW_OCCLUDED 9u // cascades: casters whose shadow nobody sees
#define ENGINE_CULL_STAT_CASCADE_HIDDEN  10u // cascades: casters behind other casters, seen from the light
#define ENGINE_CULL_STAT_CLUSTERS        11u // camera: clusters tested
#define ENGINE_CULL_STAT_CLUSTERS_DRAWN  12u // camera: clusters drawn
#define ENGINE_CULL_STAT_COUNT           13u

// Culling view flags (GpuCulling.h kCullView*, gpu_cull.comp VIEW_*).
#define ENGINE_CULL_VIEW_SHADOW           1u
#define ENGINE_CULL_VIEW_CAMERA_EARLY     2u
#define ENGINE_CULL_VIEW_CAMERA_LATE      4u
#define ENGINE_CULL_VIEW_OCCLUSION        8u
#define ENGINE_CULL_VIEW_SPHERE           16u
#define ENGINE_CULL_VIEW_SHADOW_OCCLUSION 32u
#define ENGINE_CULL_VIEW_CASCADE_EARLY    64u  // sun cascade, two-phase occlusion from the light: visible last time
#define ENGINE_CULL_VIEW_CASCADE_LATE     128u // the rest, against the Hi-Z of the early pass
#define ENGINE_CULL_VIEW_CASCADE_SHIFT    8u   // both: cascade index (2 bits)
#define ENGINE_CULL_VIEW_CLUSTERS         1024u // draws with clusters go through cluster_cull.comp

// Cluster culling (gpu_cull.comp emits items, cluster_cull.comp turns them into commands).
#define ENGINE_CLUSTER_GROUP_SIZE     64  // clusters per work item = local size of cluster_cull.comp
#define ENGINE_CLUSTER_CAMERA_BUCKETS 4   // the glTF material buckets (custom materials: whole draws)
#define ENGINE_CLUSTER_SHADOW_BUCKETS 2
#define ENGINE_CLUSTER_PASSES         3   // culling passes of a frame: early, camera late, cascades late
#define ENGINE_CLUSTER_RECHECK        0x80000000u // item flag: drawn early, only what the early test hid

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

// Pre-registered samplers, fixed bindless indices (Bindless.h DefaultSampler, bindless.glsl SAMPLER_*).
#define ENGINE_SAMPLER_LINEAR_REPEAT 0u
#define ENGINE_SAMPLER_LINEAR_CLAMP  1u
#define ENGINE_SAMPLER_NEAREST_CLAMP 2u
#define ENGINE_SAMPLER_SHADOW        3u // comparison sampler (reverse-Z: GREATER_OR_EQUAL)
#define ENGINE_SAMPLER_COUNT         4u

// Particle draw flags and facing modes (ParticleRenderer.cpp, particle.glsl PARTICLE_* / FACING_*).
#define ENGINE_PARTICLE_SOFT     1u
#define ENGINE_PARTICLE_TEXTURED 2u
#define ENGINE_PARTICLE_ADDITIVE 4u
#define ENGINE_PARTICLE_SHADE    8u  // meshes
#define ENGINE_PARTICLE_ALIGN    16u // meshes: +Z along the velocity
#define ENGINE_PARTICLE_REPEAT   32u // ribbons tiled along their length
#define ENGINE_PARTICLE_SORTED   64u // draw order from ParticlePush::order (GPU emitters)
#define ENGINE_PARTICLE_MESH     128u // mesh particles (custom materials)
#define ENGINE_PARTICLE_FACING_CAMERA   0u // ParticleFacing::Camera
#define ENGINE_PARTICLE_FACING_VELOCITY 1u // ParticleFacing::Velocity
#define ENGINE_PARTICLE_FACING_AXIS     2u // ParticleFacing::Axis
#define ENGINE_PARTICLE_FACING_RIBBON   3u // ribbon draws

// Sprites (SpriteBatch.h, sprite.glsl).
#define ENGINE_SPRITE_LIT    1u
#define ENGINE_SPRITE_SMOOTH 2u // linear filtering (else the nearest pixel: pixel art)
#define ENGINE_SPRITE_TILES  4u // a chunk of a tile map
#define ENGINE_TILE_CHUNK_SIZE 16u

// Bounced light (GiRenderer.h, gi_common.glsl).
#define ENGINE_GI_RAYS         64u // rays per probe and update, also the texels of a probe's distance map
#define ENGINE_GI_DISTANCE_MAP 8   // octahedral distance map, texels per side
#define ENGINE_GI_STACK        32  // levels of a ray tree at most (GiBvh.cpp keeps to it)
#define ENGINE_GI_DOUBLE_SIDED 1u  // GiInstance::flags
#define ENGINE_GI_TERRAIN      2u

// GPU-simulated particles (GpuParticles.h, particle_simulate.comp, particle_sort.comp).
#define ENGINE_PGPU_GROUP_SIZE    64
#define ENGINE_PGPU_CURVE_SAMPLES 128
#define ENGINE_PGPU_MAX_STEPS     64u // integration steps per particle and frame (warmup, hidden views)
#define ENGINE_PGPU_MODE_SPAWN    0u  // ParticleSimulatePush::mode
#define ENGINE_PGPU_MODE_UPDATE   1u
#define ENGINE_PGPU_OP_ACCELERATE 0u // GpuParticleOp::type: v = acceleration
#define ENGINE_PGPU_OP_DRAG       1u // a = coefficient
#define ENGINE_PGPU_OP_CURL       2u // a = strength, b = frequency, c = scroll
#define ENGINE_PGPU_OP_ATTRACT    3u // v = target, a = strength, b = radius, c = kill radius
#define ENGINE_PGPU_OP_LIMIT      4u // a = max speed
#define ENGINE_PGPU_OP_KILL_BOX    5u // v = center, w = half extents, a != 0: inverted
#define ENGINE_PGPU_OP_KILL_SPHERE 6u // v = center, w.x = radius, a != 0: inverted
#define ENGINE_PGPU_FLAG_AXIS     1u // meshes not aligned to the velocity: output their spin axis
#define ENGINE_PGPU_FLAG_SUBUV_LIFE 2u // sprite sheet over life
#define ENGINE_PGPU_FLAG_SUBUV_FPS  4u // ... at a fixed rate
#define ENGINE_PGPU_SORT_GROUP    128 // particle_sort.comp: local size, sorts blocks of twice as many
#define ENGINE_PGPU_SORT_KEYS     0u  // ParticleSortPush::mode
#define ENGINE_PGPU_SORT_LOCAL    1u
#define ENGINE_PGPU_SORT_FLIP     2u
#define ENGINE_PGPU_SORT_DISPERSE 3u
#define ENGINE_PGPU_SORT_FINISH   4u

#endif
