# Rendering

The `SceneRenderer` renders a `Scene` through a camera into the swapchain or into any `RenderOutput`
(image, view, format, extent; layout `COLOR_ATTACHMENT_OPTIMAL` in and out). All scene targets
(depth, HDR, AO, velocity, IDs) are sized to the scene resolution (the output extent, or
`taa.renderScale` of it), TAA history and bloom to the output extent; the tonemap pipeline is
created lazily per output format. A SceneRenderer must render at most once per frame (per-frame
buffers such as particle data are overwritten).

## Frame order

This list is the authoritative order of `SceneRenderer::Render`.

1. Environment/IBL update (compute, only when the sky settings change)
2. GPU scene upload: changed instances, draw records, batches, palettes (`scatter.comp`); particle
   and terrain preparation (instance data, terrain texture updates, foliage)
3. GPU culling, early phase (GPU path): every draw against the camera's early view, the cascades
   and the local shadow views; indirect commands per bucket
4. Cascaded shadow maps **here** when they are not culled against the camera Hi-Z (CPU path,
   occlusion or `shadowOcclusion` off, `freeze`)
5. Local shadow atlas: only tiles whose light or casters changed (the atlas is cached)
6. Depth/normal prepass, early phase (normals + roughness, velocity, entity IDs) → Hi-Z → GPU
   culling late phase → prepass late phase
7. Cascaded shadow maps **here** with shadow occlusion (GPU path + occlusion): casters whose shadow
   volume lies behind the camera Hi-Z are skipped
8. GTAO (+ temporal accumulation, denoise)
9. Light and decal clustering (`light_cull.comp`)
10. SSR, volumetric fog
11. Lighting pass: opaque (depth `EQUAL`), terrain, foliage, sky, sorted transparents, particles
12. TAA resolve
13. Bloom and auto exposure (on the resolved image)
14. Tonemap (+ sharpening, debug views, selection outline), text overlay

`ResetHistory()` (camera cut) resets every temporal state: TAA, temporal AO, fog and reflection
history and last frame's HDR image (SSR without TAA). The editor and player call it on
Play/Stop/New/Open and level changes.

Views without perspective and sprites (drawn after the sky, before transparents): [2d.md](2d.md).

## Shading

- **PBR** (`pbr.glsl`, `mesh_shading.glsl`): glTF metallic-roughness, GGX + height-correlated Smith
  + Schlick, Lambert diffuse, roughness floor 0.045; IBL split-sum with multiple scattering
  (Fdez-Agüera). AO applies to indirect light only.
- **`ShadeSurface`** (`include/shading.glsl`) is shared by meshes, terrain and custom materials:
  decals, sun and local shadows, clustered lights, IBL, SSR, AO, fog, cascade debug.
- **Normal mapping** (`surface.glsl`): tangents when present, otherwise a derivative-based frame.
- **Environment** (`Environment`): analytic sky (`sky.glsl`, same function for skybox and IBL; IBL
  without the sun disc) → env cube 256² (9 mips) → irradiance 32² (512 cosine samples) + prefiltered
  128² (5 mips = roughness 0…1, 256 GGX samples, filtered importance sampling) + BRDF LUT 256² (once).
  Regenerated completely whenever the sun changes.
- **Tonemap:** PBR Neutral, ACES fitted or none; exposure; bloom mix
  (`mix(hdr, bloom, strength)` before exposure).

## Shadows

### Cascaded shadow maps

`ShadowSettings` (default 4 × 2048² = 64 MB; 4096² costs four times the fill and memory whatever the window size; resolution clamped to 16..4096 by `ShadowMapResolution`, max distance 60, λ 0.8, constant/slope bias, normal offset in
texels, PCF radius, 10 % blend band, debug tint). `ComputeCascades`: practical split, bounding sphere
per slice (rotation invariant, quantized radius), texel snapping in light space, Reverse-Z ortho.
D32 array map, layer views as attachments. Pass: no culling, depth clamp (pancaking), negative depth
bias, alpha-mask pipeline. Sampling: cascade by view depth, 16 Poisson taps × 2×2 hardware PCF, IGN
rotation, cross-fade to the next cascade, geometric normal for the offset.

**Cached far cascades** (`ShadowSettings::cacheFar`, default on; `CascadeCache`): the far half of the
cascades (2 and 3 of 4) covers 12.5 % more than its slice and keeps its layer across frames. It is
drawn again at once when the slice leaves the map, the settings change or the map is recreated; every
2nd / 4th frame while a caster in it changes (`SpatialIndex::ChangedRegions`, `GpuScene::PoseRegions`
for skinned and morphed meshes), the sun moves, terrain LODs follow the camera, foliage casts shadows
or a material displaces vertices; and every 32 frames otherwise. Shading uses the matrices the map was
drawn with. Cached cascades are not culled against the camera Hi-Z (they outlive that camera).
`Stats().cascadesDrawn`.

**Cascade occlusion** (`CullingSettings::shadowHiZ`, default on, GPU path): casters hidden from the sun
behind others are skipped, with the two passes of the camera: what was visible in this cascade last time
is drawn first, its depth becomes a Hi-Z per cascade (from 1/4 of the map's size), the rest is tested
against it and drawn in a second pass. The image does not change (tested). Used when a frame has at least
`shadowHiZMinDraws` (1024) shadow draws, below that the extra passes cost more than they save.
`Stats().shadowHidden`.

### Local light shadows

- `Light::castShadows` (default on). `LocalShadowSettings`: atlas 4096² D32 (power of two; recreated
  on change, freed when disabled), max 8 lights, tiles 128–1024 px, bias, normal bias 1.5 texels,
  filter radius 1.5 texels.
- Candidates are visible shadow-casting lights ranked by the screen size of their range sphere.
  Spot lights get one tile, point lights six cube faces at half size; tiles halve until they fit.
- Projections: Reverse-Z perspective with infinite far, near = 0.5 % of the range; spot FOV
  = 2 · outer (max 85°), point lights 90° per face; both widened by the PCF border so filtering stays
  inside the tile (no cube seams).
- **Cache:** `ShadowTileAllocator` (buddy/quadtree) keeps each light's tiles. A view is re-rendered
  only when its view-projection changes, the bias changes, a `ChangedRegion` intersects the light's
  range, or the atlas was recreated. The atlas stays in `SHADER_READ_ONLY` between frames; only
  re-rendered tiles are cleared. Lights outside the view/budget lose their cache.
- Sampling: face by major axis, normal offset scaled by texel size × distance, 16 rotated Poisson taps
  × hardware PCF, clamped to the tile.

### Soft shadows (PCSS)

Contact-hardening shadows (Fernando 2005), off by default: `ShadowSettings::sunAngle` (degrees,
angular diameter; real sun 0.53) for the cascades, `Light::sourceRadius` (world units) per local
light; `maxSoftness` (texels, ≤ 64) limits the filter in both. A 16-tap blocker search (raw depth,
nearest sampler) over `maxSoftness` averages the occluders' depth; no occluder = lit without PCF.
Penumbra: cascades `(blocker − receiver) × depth range × 2 tan(angle / 2)` (`Cascade::depthRange`),
local lights `sourceRadius × (receiver − blocker) / blocker` with distances from reverse-Z depth
(`near / depth`, `GpuShadowView::params.yz`); converted to texels and clamped to
[`filterRadius`, `maxSoftness`]. Tiles of lights with a source radius get a border of `maxSoftness`
texels. glTF lights have no source size (cooked model lights keep 0).

## Ambient occlusion, exposure, bloom

- **Prepass + GTAO:** `depth_normal.frag` (alpha test, normal mapping, view-space normals RGBA16F);
  the lighting pass tests depth `EQUAL` without writes. GTAO in full resolution (XeGTAO slice
  formula, 2 slices × 4 steps per side, quadratic step distribution, falloff, IGN noise) → 5×5
  bilateral denoise. `AoSettings` (radius in world units, falloff, power, slices, steps, sharpness).
  Material AO and GTAO are combined with `min`; specular occlusion after Lagarde.
- **Temporal AO** (`AoSettings::temporal`, default on, only with TAA): the GTAO noise rotates every
  frame (golden ratio offset) and each frame traces half the slices, but at least 2 (one slice per
  pixel is biased dark: its estimate clamps at 1 far more often). `gtao_temporal.comp` reprojects
  last frame's result with the motion vectors, clamps it to the 3×3 range of this frame's raw AO
  (no ghosting after disocclusion) and blends 85 % history; the bilateral denoise filters the
  accumulation (ping-pong history at scene resolution, reset with `ResetHistory()` and resizes).
- **Auto exposure:** 256-bin luminance histogram (log2 −10…+6, shared-memory atomics) → average pass
  (geometric mean without the black bin, exponential adaptation) → `ExposureState` (BDA) → tonemap.
  Key 0.3; `post.exposure` is compensation. Readback per frame slot → `Stats().exposure`.
- **Bloom:** half resolution, up to 6 mips, 13-tap downsample (Karis average on the first),
  3×3 tent upsample (additive). `PostSettings`: bloom, strength 0.04, radius 0.005.

## Clustered Forward+ lights

- `Light` component: point/spot, color, intensity in candela on the scale of the sun's illuminance
  (E = I/d²; sun = 3.0), range (0 = derived from intensity with cutoff 0.005), inner/outer cone
  half-angles. Position/direction from the world transform (local −Z). glTF `KHR_lights_punctual`
  point/spot lights are imported (directional lights are ignored with a warning).
- CPU frustum culling (max `kMaxVisibleLights` 4096) → `GpuLight` list.
- Cluster grid **16 × 9 × 24** (logarithmic depth from the near plane to `clusterFar` 300, last slice
  to infinity), 256 light indices per cluster (+ up to 32 decals). `light_cull.comp`: one thread per
  cluster, lights in shared memory, sphere-vs-AABB, spot cone test (Wronski).
- Debug view `LightClusters` (heatmap, white = full list).

## GPU-driven rendering

- **GeometryPool** (`Renderer::Geometry()`): five fixed buffers (vertices 4 M, indices 16 M,
  materials 64 k, submeshes 256 k, morph deltas 4 M; concurrent sharing), best-fit `RangeAllocator` per pool. A full pool
  is a load error. Models own `PoolRange`s that are freed with `DeferCall`.
- **GpuScene** (private, per SceneRenderer): persistent instances (one `GpuInstance` per
  `MeshRenderer`), draw records (instance × submesh), batches (submesh + winding + material slot →
  refcount; `instanceBase` = prefix sum). Changes come from the SpatialIndex; uploads only touch
  changed entries via `scatter.comp`; buffers grow by reallocation + full re-upload.
- **GpuCulling** (private): views per frame = camera early, camera late, cascades, local shadow tiles
  to re-render. `gpu_cull.comp` phase 0 (frustum, Arvo world AABB), phase 1 (camera late: frustum +
  Hi-Z, writes visibility; also the casters outside the camera's view), phase 3 (cascades late: against
  the cascade's Hi-Z), phase 2 (one `VkDrawIndexedIndirectCommand` per batch × view with atomic
  counters per bucket). Drawing uses `vkCmdDrawIndexedIndirectCount` per bucket. Records and batches
  are dispatched over x and y (`DispatchGrid`: x ≤ 65535 groups), the view in z.
- **Two-phase occlusion:** prepass early (records visible last frame) → Hi-Z (`hiz.comp`, min
  reduction, level 0 = half resolution) → late culling → prepass late. A box is occluded when its
  nearest depth is behind the Hi-Z minimum at the level where it covers ≤ 2×2 texels.
- **Clusters (meshlets):** submesh levels with ≥ 1024 triangles are split into clusters of up to 128
  neighbouring triangles (`BuildMeshClusters`, box + normal cone, see [assets.md](assets.md)). In the
  camera and cascade views `gpu_cull.comp` hands such draws to `cluster_cull.comp`, dispatched
  indirectly after each culling phase; runs of visible clusters become one indexed indirect command, so
  no mesh shader support is needed. The early camera pass tests frustum, cone (not for double-sided
  materials) and **last frame's** Hi-Z with last frame's camera and object matrix; the late pass
  repeats exactly that test (`ENGINE_CLUSTER_RECHECK`) and draws what it left out unless this frame's
  Hi-Z hides it, so nothing is missing in any frame. Hence two camera pyramids take turns. Cascades
  test the frustum and, in the late pass, the cascade's Hi-Z (no cone: shadow maps draw both faces).
  Whole draws remain for skinned / morphed meshes, custom materials, blended draws, local lights, and
  whenever a frame's cluster buffers (65535 items per pass, 32768 commands per view) are full.
- **Buckets:** camera 0–3 (double-sided × mirrored), 4 blend (sorted on the CPU), `5 + 2·slot +
  mirrored` per custom material; shadow 0/1 (alpha-masked or not), `2 + slot` per custom material,
  `kBucketNone` = casts no shadow. Bucket offsets are prefix sums uploaded for the culling shader.
- **CPU path** (fallback/reference): BVH query → draw records → transient visible list →
  `vkCmdDrawIndexed`. Same shaders and data; image equality with the GPU path is tested. Both paths
  grow the bounds of draws whose material has a world position offset by its `maxDisplacement`; on
  the CPU path the BVH (undisplaced bounds) is queried with `Frustum::Expanded` by the largest
  displacement × √3, displaced meshes are then tested per submesh with grown boxes and the others
  against the real frustum.
- **Shared constants:** `engine/shaders/include/engine_shared.h` holds every constant both sides use
  (cluster grid, light-cull / cull / scatter group sizes, cull counter indices, view flags,
  visible-entry bits, instance/material flags, buckets, cascades, fog tile size, default sampler
  indices, particle flags and facing modes) as plain `#define`s, included by the C++ headers and the
  GLSL includes (also for runtime material and hot-reload compilation). GLSL keeps its short names
  (`SAMPLER_*`, `PARTICLE_*`, `FACING_*`, `STAT_*`, `VISIBLE_*`, …) only as aliases of the
  `ENGINE_*` values; C++ enums and structs that mirror them (`DefaultSampler`, `ParticleFacing`,
  `GpuCullStats` field order) and mirrored structs (exact size) are checked by `static_assert`s.
- `CullingSettings`: gpuDriven (default on), occlusion, freeze (debug), Hi-Z debug level, LODs,
  clusters (default on; counters `SceneRenderStats::meshClusters` / `meshClustersDrawn`).
  Debug views `HiZ`, `Culling` (late draws tinted orange).

## LODs

Meshes get up to 4 LODs at import (see [assets.md](assets.md)). `SelectLod` (identical in GLSL and
C++) picks the coarsest level with `error · maxScale · pixelsPerUnit / lodPixelError ≤ distance −
radius`; all views choose by the camera. LOD changes cross-fade with a dither over a 20 % band (not in
shadows). `CullingSettings`: lod, lodPixelError (1 px, saved in scenes), forceLod. Debug view `Lod`.
Skinned meshes choose from their pose bounds (`skinnedBoundsMin/Max`, LOD 0 until those are known);
the simplifier keeps existing vertices, so every level keeps its skin influences.

## Morph targets

`mesh.vert` and `shadow.vert` call `ApplyMorph` (mesh_common.glsl) for instances with
`morphWeightOffset != ~0u`: the weighted deltas of `FrameData.morphDeltas` (pool) for the vertex's
index inside `GpuSubmesh.morph` (first delta, targets, first vertex, count), with
`FrameData.morphWeights` (this frame) and `prevMorphWeights` (motion vectors). See
[scene.md](scene.md#skeletal-animation-playback).

## Transparency

Alpha-blended submeshes go through `mesh_blend.frag`, sorted back to front per object; shadows use the
alpha test. Custom translucent materials are sorted together with glTF transparents.

## TAA

`TaaSettings` (enabled, feedback 0.9, sharpness 0.25). Halton(2,3) jitter (8 positions) as a
clip-space translation; `FrameUniforms` also carry `prevViewProj` and `unjitteredViewProj` (culling
uses the unjittered one). The prepass writes a velocity target (R16G16, UV delta); `prevModel` and
`prevJointOffset` give motion for moved and skinned meshes; particles/transparents write velocity by
coverage, opaque meshes and the sky do not. `taa.comp`: YCoCg variance clipping (3×3), Catmull-Rom
history (5 taps), velocity of the nearest depth, sky by camera reprojection, Karis weights. Debug view
`Velocity`. Pixel-exact image comparisons in tests must disable TAA.

**Upscaling** (`TaaSettings::renderScale`, 0.5–1, only with TAA): depth, HDR, normals, velocity, AO,
SSR, entity IDs, Hi-Z and the jitter use the scene resolution (`renderScale` × output per axis,
`Stats().renderWidth/Height`); TAA history, bloom, exposure and tone mapping use the output. Each
output pixel takes the scene sample nearest to it (jittered position), weighted by a Gaussian of the
distance in output pixels; the 3×3 variance box comes from the texels under the pixel center (stable
over the jitter) and the sky reprojection removes the jitter (output pixels are unjittered). The tone
mapping pass reads IDs and debug textures at `gl_FragCoord × inputScale`; picking scales the request.

**User performance settings** (`RenderQuality.h`; on the `SceneRenderer`, never stored in scenes):

- `quality` (`GraphicsQuality` Low / Medium / High): `LimitQuality` lowers a copy of the scene's
  settings for the frame and never raises one. Low: 1024² cascades without PCSS, 2 shadowed lights, no
  AO, SSR or volumetric fog, 75 % render scale, LOD error 2 px. Medium: 2048² cascades, 4 shadowed
  lights, 32 SSR steps, LOD error 1.5 px. High: the scene's settings.
- `details` (`GraphicsDetails`, one `DetailLevel` per `GraphicsTopic`: shadows, ambient occlusion, reflections, light fog,
  smooth edges, distant detail): *Auto* follows the quality, any other level replaces it in both directions, but never exceeds the
  scene's own settings. `HasLevel` tells which levels a topic has (fog and smooth edges: on and off), `LevelOf` what *Auto* means.
  Set in the editor's *Performance* section, in the player's options menu and with the nodes *Set / Get Graphics Detail*.
- `dynamicResolution` (target FPS, lowest scale; needs TAA and GPU timestamps):
  `RenderScaleController` averages 12 GPU frame times and moves the scale in steps of 5 %: down when
  the average exceeds 92 % of the budget, up when the next step is predicted to fit, no way up for 600
  frames after a step up that did not. Changing the scale recreates the scene-sized targets only; the
  TAA history and bloom stay.

## Decals

`Decal` component (half extents, albedo/normal/mask/emissive textures, color, emissive,
roughness/metallic + material opacity, normal strength, angle fade, edge fade, sort order,
lifetime/fade-out/age). CPU frustum culling, sorted by sort order then UUID, up to 1024 visible;
`light_cull.comp` fills per-cluster decal lists (32 per cluster, order preserved); `decals.glsl`
applies them in `ShadeSurface` before lighting (opaque only). Textures come from the AssetManager
texture table and are released after 300 unused frames through `AssetLeaseCache` (like terrain
layers, foliage meshes and particle assets). `UpdateDecals(scene, dt)` ages and destroys
decals (player, editor Play, sandbox).

## Screen-space reflections

`SsrSettings` (intensity, max roughness 0.5, thickness, max distance, steps, feedback). Closest-depth
pyramid (`ssr_hiz.comp`, full-resolution level 0), Hi-Z trace in half resolution with a rotating 2×2
phase (`ssr_trace.comp`), color from the previous frame (TAA history, or HDR without TAA), temporal
resolve with neighborhood clamp (`ssr_resolve.comp`), separable roughness blur (`ssr_blur.comp`).
Lighting blends IBL radiance by confidence × intensity. Debug view `Reflections`.

## Fog

- **Height fog** (`FogSettings`, off by default): density · exp(−falloff · (y − baseHeight)),
  closed-form integral along the ray, start distance, max opacity, color = albedo · (sun · HG phase +
  sky ambient). Applied to meshes, sky and particles via `fog.glsl`.
- **Volumetric fog** (`volumetric`, distance 64 m): froxel grid ⌈W/16⌉ × ⌈H/16⌉ × 64 slices
  (quadratic depth distribution), RGBA16F 3D images (bindless 5/6). `fog_inject.comp`: density
  (height fog + `FogVolume` boxes with edge fade, up to 64), sun × cascade shadow (one PCF tap) × HG,
  clustered lights × local shadows × HG, sky ambient, emission; jittered depth and temporal
  reprojection (history reset on settings change). `fog_integrate.comp`: front-to-back per column
  (energy-conserving, Hillaire). Beyond the grid the analytic fog continues.
- Shadow maps are read from compute shaders too (barriers include the compute stage).

## Picking and selection outline

`SceneRenderer::overlay` (picking, outlined entities, color). `depth_normal_id.frag` writes the entity
slot + 1 into an R32_UINT target; `RequestPick(x, y)` copies one pixel into a per-frame readback
buffer and `TakePickResult()` returns it `kFramesInFlight` frames later. The outline is computed in
the tonemap pass from a bitset of selected slots (edge where selection differs in a 5×5 pattern).

## Text overlay and profiling

- `TextOverlay`: stb_easy_font quads from the transient buffer, alpha blended, shadowed; used by the
  player for Print String output and loading screens.
- `GpuProfiler` (`Renderer::Profiler()`): timestamp query pool per frame slot (48 scopes), RAII
  `GpuScope`; results are read `kFramesInFlight` frames later without stalls.
- Shader hot reload and the pipeline cache are described in [assets.md](assets.md).

## Debug views and stats

Debug views (tonemap): AO, normals, light clusters, shadow atlas, Hi-Z, culling, LOD, velocity,
reflections. Two change the shading itself (`frame.aoInfo.z`, `ShadeSurface`): **Unlit** returns base color + emissive, with a plain
background and without fog, reflections, bloom, exposure and tone mapping (the adapted exposure is kept for afterwards); **LightOnly**
shades every surface as gray non-metal. Effects with own unlit materials look the same in both. `SceneRenderer::Stats()` reports draws, culling counters, lights, shadow tiles, GPU
culling counters (two frames old), particles, terrain/foliage and fog statistics.
