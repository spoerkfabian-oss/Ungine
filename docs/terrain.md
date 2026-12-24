# Terrain

## Data (`Terrain/TerrainData.h`)

`.uterrain` = "UTRN" v1: JSON settings followed by raw data; paths relative to the file. Content
moves repair them (`StoredPathDocument::Terrain`): `ReplaceTerrainFileSettings` swaps the settings
and keeps the raw data byte for byte.

- Square height grid (`resolution` samples, uint16 × heightScale / 65535, row-major z/x).
- Splat map `splatResolution`² × 8 weights (interleaved).
- Hole mask (per cell, +x/+z of the sample).
- Up to 8 `TerrainLayer`s (albedo/normal/ORM textures, tint, tiling in meters, roughness/metallic/
  normal strength) and `triplanarSlope`; `material` (optional `.umat`/`.uminst`).
- Up to 8 `FoliageLayer`s (Grass or Mesh, texture or mesh + index, density per m², width/height, scale
  range, base/tip color, wind, view distance, max slope, align to normal, shadows, seed, density map
  at splat resolution, optional `material`).
- Helpers: `MakeFlatTerrain`, `SanitizeTerrain`, `TerrainHeight / Normal / Hole` (terrain space =
  meters from the −X/−Z corner), `RaycastTerrain` (half-cell steps + bisection, holes skipped),
  `Save/LoadTerrain` (VFS), `Import/ExportHeightmap` (8/16-bit PNG via stb and an own 16-bit PNG
  encoder; RAW/R16 little endian; other sizes are resampled bilinearly), `ResizeTerrain` (other sample
  counts, same look), `ExportSplatmaps` (layers 1–4 as RGBA in `<name>_0.png`, 5–8 in `<name>_1.png`),
  `ExportTerrainObj`.
- `generator` (optional, JSON `generator`): the recipe the terrain was generated with; older versions
  ignore it.

## Generator (`Terrain/TerrainRecipe.h`, `Terrain/TerrainGenerator.h`)

`GenerateTerrain(input, control)` is a pure function on copies: any thread, cancellable, progress. The
same input gives the same terrain, whatever the number of threads (one compiler and CPU family; other ones may
round differently).

- `TerrainRecipe` = seed + up to 32 **steps** from top to bottom + up to 32 **layer rules**.
  Heights are fractions of the height scale; lengths are meters, so noise looks alike at every resolution.
- Steps: *Noise* (Perlin, simplex, ridged multifractal, billow; octaves, bend = domain warp; blends Add,
  Subtract, Multiply, Max, Min), *Island*, *Levels*, *Terraces*, *Smooth*, *Thermal erosion* (loose ground slides
  down to an angle; no ground is lost), *Water erosion* (raindrops that carry ground).
- Water erosion works in tiles: those running at the same time are so far apart that their drops never
  meet (4 phases, 16 rounds). That gives all cores work without changing the result. Release build on 4 cores:
  257² under 0.1 s, 1025² about 2 s, 2049² about 8 s. It depends on the resolution (its streams are a few
  samples wide): choose the resolution before the fine tuning.
- Rules paint a layer where height, slope and moisture fit, soft edges, the last rule on top, layer 0
  underneath. `TerrainMoisture`: rain flows to the lowest neighbor; 1 = where much water gathers.
- `fromCurrent`: the steps change the heights as they are (erosion on a sculpted or imported terrain); each
  run does it again. No steps: only the rules paint.
- `SetTerrainPreset`: Hills, Mountains, Island, Mesas, Dunes; adds the layers Grass, Rock, Sand, Snow
  (colors) or uses layers with these names.
- Reading skips unknown steps and clamps every value; a recipe of a newer version is ignored.

## Component

`Terrain{data, castShadows, collision, navigation, lodDistance 24, foliageDensity, foliageDistance}`:
the grid is centered on the entity's world X/Z, height 0 = world Y; rotation and scale are ignored.
JSON `terrain` (path relative to the scene), undo, prefab overrides, reference repair, cooker checks.

## TerrainStore

Process-wide, main thread: one shared copy per path (renderer, physics, navigation, editor), mtime
check once per second (a changed file swaps everything), `Provide` (unsaved), `MarkDirty(path, kinds,
rect)` (heights/splat/holes/foliage/settings; kinds 0 = only "edited" for live values),
`Revision / ChangesSince` (union of normalized rectangles; > 256 edits or settings → full), `Save`,
`Dirty`, `Reload`, `Clear`.

## Rendering (`src/Renderer/TerrainRenderer`)

- CDLOD quadtree of 32-quad patches (power-of-two patch count, min/max per leaf patch); level l
  covers `lodDistance · 2^l`; vertices morph to the next coarser grid by camera distance.
- Heights from an R16 texture (bilinear), normals by central differences, splat from two RGBA8 maps,
  holes from an R8 map (`texelFetch`, `discard`).
- Passes: early prepass (feeds Hi-Z; picking returns the terrain entity), cascades (nodes per cascade
  frustum, LOD by camera), lighting (depth `EQUAL`). Only changed rectangles are uploaded (own staging
  buffers with a reuse barrier); splat changes convert only the rectangle (rectangle-sized buffers).
- `terrain.frag`: weighted layers, triplanar projection above `triplanarSlope` (three projections with
  detail normals), then the shared `ShadeSurface`. Layer textures come from the texture table and are
  released after 300 unused frames.

- **Custom material** (`TerrainData::material`): the graph replaces the look of the whole terrain. The node
  *Terrain Layers* gives the painted mix, *Terrain Layer Weight* one layer (0–7); UV = world x/z in meters,
  Object Position = the terrain's center. Prepass, picking and lighting pipelines per shader set
  (`MaterialPipelineCache`, freed after 240 unused frames); the prepass evaluates the layers without their
  textures (roughness for SSR). The built-in look shows while the material loads or when it is broken.
  Masked materials cut holes, but not into the terrain's shadow; no world position offset; translucent and
  additive ones are drawn opaque.

## Foliage (`include/foliage.glsl`)

- `FoliageLayer::material` replaces the texture / glTF materials (also the mask in the shadow pass). The
  layer's color multiplies the base color unless the graph reads *Particle Color*; blades get UVs across and
  along the blade; Object Position = where the plant stands. Same limits as for the terrain.
- Scattered per 16 m chunk on the CPU (jittered grid, spacing 1/√density, density map as probability,
  hash RNG per seed/chunk/cell → deterministic); the list is shuffled so every prefix is a uniform
  thinning. Cached until the density-map rectangle or scatter settings change.
- Instance = terrain position + 8-bit yaw/scale/key/tint (16 B). **Height, holes and slope are applied
  in the shader** from the height field, so sculpting moves foliage without rescattering.
- Per view: chunks in range (frustum + min/max box) → prefix by distance (thinned to 30 % beyond 40 %
  of the view distance, the last 15 % shrink); instances of all views in one host buffer per frame
  slot (≤ 1 M).
- Kinds: procedural blades (15 vertices, bent, normal tilted towards the ground normal), crossed
  texture cards (12 vertices, alpha test), pool meshes (`vkCmdDrawIndexed` per submesh, LOD 0).
- Wind (direction + gusts, amplitude ∝ height²) with motion vectors; shadows per layer flag in the
  cascades.

## Physics and navigation

- Jolt `HeightFieldShape` (static, layer 0) per terrain entity when `collision` is on. A sample has no
  collision only when all four cells around it are holes (Jolt removes triangles per vertex, so
  single-cell holes stay solid). Height/hole changes rebuild the shape (outside a step at most 4×/s);
  moving the entity calls SetPosition.
- Navigation source per terrain when `navigation` is on (see [navigation.md](navigation.md)); the
  signature hashes heights/holes/origin (bake-stable); edits dirty only their rectangle (checked ≤ 2×/s).

## Editor (`editor/src/TerrainTools.cpp`)

- **Terrain** window (when a terrain is selected): Save/Revert (dirty indicator), Import heightmap, Export
  (heightmap, layer weights, OBJ; 512/1024/2048 or the terrain's size), *Map*, *Generator*, tools Select/Raise/Lower/Smooth/Flatten/Paint/Holes/Foliage (`TerrainBrush`: radius,
  strength, falloff, layer, erase, flatten target; Shift+click picks the height, Ctrl inverts), layer
  list (selection = paint target, textures via "…" or drag & drop, tint/tiling/material, add/remove
  with weight redistribution), foliage list, size/height scale/triplanar settings.
- Strokes: left-drag in the viewport (gizmo and selection off), brush circle on the surface. **One
  undo step per stroke** (`CaptureTerrainRegion` before/after in the touched rectangle); field edits
  commit one step when no widget is active.
- **Generator** (`TerrainGeneratorPanel.cpp`, `TerrainGeneration` = background run): presets, seed, step and
  rule lists (on/off, up/down, remove). *Live*: a changed recipe generates by itself, the viewport is the 3D
  preview; runs over 0.5 s start over when a value changes. Live begins with the first Generate and ends with a
  stroke or an import, so it never wipes handwork. Recipe, layers, heights and weights are **one undo step**
  (kept up to 1 GB, the oldest heights go first). Undo, strokes and another selection stop a run; results wait while playing.
- **Map**: 256² picture from above: layers, contour lines, height, slope, moisture.
- *Resolution* (129–4097) resamples the terrain; a generated one is then generated again with the finer detail.
- Saving the scene (or Save all) saves changed terrains; New/Open discard unsaved terrain edits.
  Hierarchy "Add → Terrain" (`CreateTerrain`: `Content/Terrains/Terrain*.uterrain`, 128 m, 257²,
  one layer + an empty grass layer), content type TER (Add → Terrain, double-click/drag & drop
  places it). Terrain editing is disabled while playing.
- API: `CreateTerrain`, `PlaceTerrain`, `TerrainBrushSettings`, `SetTerrainToolEnabled`,
  `TerrainToolActive`, `ApplyTerrainStroke`, `GenerateTerrainHeights`, `TerrainGenerationBusy`, `SaveTerrains`.

## Blueprint and cooker

*Get Terrain Height* (location → world height, normal, found, terrain; not found over holes/outside).
The cooker cooks layer textures as Color/Normal/Linear and foliage cards as Color, checks meshes and
packs `.uterrain` raw.
