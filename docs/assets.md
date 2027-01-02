# Assets, cooking and packaging

## AssetManager basics

- Handles (`AssetHandle<T>`, `ModelHandle`, `TextureHandle`, `SoundHandle`, `MaterialHandle`) are
  index + generation; 0 is null. **Handles do not keep assets alive** — the reference count does.
- `LoadModel(path)` caches by normalized absolute path (refcount + 1) and loads on the ThreadPool.
  `Update()` (main thread, every frame) moves results through Uploading → Ready and publishes
  `AssetLoadedEvent<T>`, `AssetReloadedEvent<T>` and `AssetFailedEvent<T>` after its loops.
- `Release` at refcount 0 frees the asset (graveyard while an upload is still running, orphan while
  a job is still running). The destructor waits for jobs, flushes uploads and frees everything.
- `CreateModel(ModelData)` registers generated geometry (same lifecycle, not cached, not saveable,
  not reloadable). `CreatePrimitive(PrimitiveDesc)` creates cached plane/box/sphere/capsule
  primitives that scenes can save. `Source(handle)` tells file, primitive or nothing.
- `MeshRenderer{ModelHandle, meshIndex}` references a mesh; the SpatialIndex and GpuScene resolve it
  with `ResolveMesh` (Ready → model, Failed → placeholder, otherwise nothing yet).
- `InstantiateModel(scene, handle, model)` creates one entity per glTF node (parents first) with a
  `ModelInstance` root and `ModelNodeRef`s. `RefreshModelInstances` re-matches nodes by name after a
  reload (renamed nodes become new entities).

## Models

Model job: `LoadGltf` → `OptimizeMeshes` → `BuildModelGeometry` (worker) → main thread: acquire
textures → `BuildModelMaterials` (materials and `GpuSubmesh` records; CPU copy in
`Model::gpuSubmeshes`). **A model is Ready only when none of its textures is still loading.**

- **meshoptimizer:** vertex cache, overdraw, vertex fetch (only for exclusive vertex ranges; skin
  influences are remapped too). **LODs:** up to 4 levels for submeshes with ≥ 256 triangles, target
  × 0.5 from LOD 0, locked borders, absolute object-space error, stop below 10 % savings. glTF
  primitives without indices get their identical vertices merged at import (`WeldVertices`), so they
  have LODs too. **Clusters:** levels with ≥ 1024 triangles are split into meshlets of up to 128 triangles
  (`ModelData::clusters`; the level's triangles are put in cluster order, their set stays the same).
  Skinned and morphed models get none.
- glTF support: meshes, PBR metallic-roughness materials (incl. normal/occlusion/emissive, alpha
  modes, double-sided), `KHR_lights_punctual` point/spot lights, skins (joints, inverse bind
  matrices, JOINTS_0/WEIGHTS_0), morph targets and animation tracks (STEP/LINEAR/CUBICSPLINE).
  Not supported: COLOR_0, samplers, UV sets > 0, basisu/webp, specular/clearcoat/transmission.
- Morph targets are read per mesh (≤ 64; position and normal deltas, names, default weights) and
  weight channels become one animation track per target; the optimizer's vertex reorder moves the
  deltas with the vertices. Cooked models (version 2) keep the morph data and track targets and
  validate morph sizes and index ranges.
- External `.bin` files and images use UTF-8 file callbacks (Unicode paths work on Windows).
- Physics gets a CPU copy of collision positions/indices (`Model::collisionPositions/Indices`).
- **Placeholder:** a failed model renders as a 1 m box with the error texture (slightly emissive);
  physics does not use it.

## Textures

- `LoadTexture(path, TextureKind)` with kinds Color (sRGB), Linear and Normal, cached per path +
  kind (the same file as Color and Linear = two assets). glTF images become sources: external files
  go through `LoadTexture`, embedded ones are shared by content hash (FNV-1a) across models and
  reloads. Models hold texture references.
- Pictures wider than 16384 pixels are used smaller (graphics cards take no more), beyond 16384 x 16384 pixels they are refused before decoding.
  glTF files may name files beside or relative to the model; absolute paths, also of another computer, are refused.
- `CookTexture` (worker): PNG/JPG/KTX2 → CPU mips (sRGB filtered in linear space, normals
  renormalized) → **BC7** (Color/Linear, bc7enc) or **BC5** (Normal, rgbcx; the shader reconstructs
  Z) → KTX2 (own reader/writer, no supercompression); RGBA8 without compression or without BC
  support. Disk cache `<cacheDirectory>/<hash>.ktx2`, key = source bytes + kind + settings + cooker
  version; LRU pruning by mtime above 4 GB. `VulkanContext::SupportsBC()`.
- **Texture table:** materials store table entries; `FrameUniforms::textureTable` maps them to
  bindless slots (copied in `BeginFrame` when changed). Entries allocated while a frame is recorded
  are written into that frame's copy too; the copy keeps room for `kTextureTableMidFrameRoom` (1024)
  of them and, past that, continues in a larger copy (later passes of the frame read the new
  address, the old copy is released with the frame). Entries 0–3 are White, Black, FlatNormal and
  **Error** (8×8 magenta checkerboard). While loading, a neutral default is used; failed color
  textures show the error texture. Entries are freed late (`FreeTextureEntry`).

## Reload, retry, hot reload and revisions

- `Reload(handle)` loads new content as *pending* and swaps it in only when uploaded (and its
  textures are ready). A failed reload keeps the old content (error text + `AssetFailedEvent`).
  Failed assets can be retried. Texture reloads only swap the table entry.
- `AssetManagerDesc` (`ApplicationDesc::assets`): texture settings (compress, cache directory,
  quality), mesh optimize settings, `hotReload`, `pollSeconds` 0.5 → mtime polling of sources and
  dependencies (external `.bin`), debounced (a change must be stable for one poll); missing files load
  when they appear.
- `Revision(handle)` changes whenever `ResolveMesh` would answer differently (Ready, Failed, reload);
  `ContentVersion()` is global. SpatialIndex, GpuScene and PhysicsWorld follow revisions.
- Sounds and materials have the same handle/refcount/reload/revision model (see
  [audio.md](audio.md) and [materials.md](materials.md)).

## Shader hot reload and pipeline cache

- `ShaderHotReload` reads glslc depfiles (`*.spv.d`), polls sources and includes (debounced),
  recompiles with the build flags (`ENGINE_GLSLC`, Debug `-g -O0`) into `.tmp` → rename and fixes
  the depfile target; on error the old SPIR-V stays (`LastError()`). It blocks the main thread and
  needs glslc + the build tree. `Renderer::SetShaderHotReload / ShaderGeneration /
  NotifyShadersChanged`; the SceneRenderer, Environment, GpuScene and GpuCulling rebuild their
  pipelines (build everything first, then swap). ImGui pipelines are excluded.
- `VkPipelineCache` persisted to `pipelines.bin` (sandbox: `asset_cache/`, projects: `Saved/`).

## Virtual file system and pak files

- `Vfs::Mount(pak, root)` (`Core/FileSystem.h`): paths below `root` come from the pak (newest mount
  first, otherwise the file system); `shared_mutex`, thread-safe. Every content reader goes through
  `Vfs::Read / ReadText / Locate / ModifiedTime / ListFiles`: assets (bytes + mtime), glTF buffers and
  images, scenes and prefabs, Blueprints, the script registry, sounds (miniaudio `ma_vfs` callbacks
  over pak ranges, streaming included).
- Pak format v2 (`.upak`; v1 paks are still read): 40-byte header (`UPAK`, version, count, flags,
  index offset/size/FNV hash), data aligned to 16 bytes, index at the end, then (flag bit 0) a 64-byte
  Ed25519 signature of the index and the 32-byte signer key. Index entry: path, offset, stored size,
  size, FNV-1a 64 of the content (identity for patches), flags (bit 0 zstd frame, bit 1 deleted) and
  the BLAKE2b-256 digest of the stored bytes (checked on every read, before decompressing; the
  signature covers it through the index). `PakWriter::Add(path, bytes, PakCompression)` compresses
  with zstd (level 9) when it saves ≥ 10 % and the ratio stays ≤ 1:1024 (the reader refuses larger
  claimed sizes); `PakCompression::None` keeps bytes as they are (the cooker does so for sounds,
  which miniaudio streams from the pak; a compressed sound is decompressed into memory). A deleted
  entry (`AddDeleted`) hides the file of older mounts and the disk (`Read`, `Exists`, `Locate`,
  `ListFiles`, cooked data). `PakFile::Open(file, requiredKey)` refuses unsigned and foreign paks.
  Entries are paths relative to the project root
  (`Content/...`, case-insensitive on Windows); entries with `..`, `.`, empty components, `\` or `:`
  are refused by `PakWriter::Add` and by `PakFile::Open`, and `ListFiles` only returns files inside
  the mount root; cooked data lives under `:cooked/…`
  (`ReadCooked`, `ReadCookedFor(file, category)`). `PakWriter` deletes the file unless `Finish`
  succeeds.

## Stored paths (`AssetPaths`)

`Assets/AssetPaths.h` is the single list of file paths stored in asset files: `VisitEntityPaths`
(components of scene / prefab entities and override patches) and `VisitDocumentPaths` (whole
scenes, Blueprints, glTF, sound cues, particle effects, animation graphs, materials and instances,
terrains, recognized by `StoredPathDocumentOf`; a terrain's paths are in the JSON settings of its
binary file, read and replaced with `TerrainFileSettings` / `ReplaceTerrainFileSettings`).
`AssetPaths_EveryPathDocumentTypeIsListed` saves one document per path-bearing serializer with every
path field set and checks that each stored value is visited. Each path carries its base (the file's folder or the project
root) and kind (plain file, model reference, percent-encoded glTF uri, image with texture kind).
Scene serialization, prefab patches, the cooker and the editor's reference repair all visit paths
through it, so a new path-bearing field is added there once. `AssetPathPins` lists the Blueprint
pins whose default is a project-relative asset path.

## Cooker

`CookProjectContent(project, pak, CookOptions)` (`Assets/ContentCooker.h`) packs everything below
`Content/` (except dot files and `.tmp`; symlinks whose target lies outside `Content/` are skipped
with a warning), sorted, reproducibly:

- glTF/GLB → `LoadGltf` + `OptimizeMeshes` (LODs, clusters) → `SerializeModelData` (`UMDL` v3 + hash
  of the mesh settings; v2 files still load and get their clusters then) as `:cooked/models/<path>`; the raw `.gltf/.glb/.bin` files are left out.
- Textures used by models (kind from the material), UI images, decal/terrain/particle/material
  textures with their kinds, and other images (as Color, with a warning) are encoded in parallel to
  `:cooked/textures/<TextureCookKey>.ktx2` (reuses the texture cache).
- Scenes, prefabs, cues, effects, animation graphs, materials and terrains are checked for missing
  references and references outside `Content/` (warnings); `.unav` and `.uterrain` go in raw.
- `CookReport` (entries, warnings, errors, counts; `Text()` = `BuildReport.txt`).
- At runtime `LoadModel` tries `LoadCookedModel` first (only if the mesh settings hash matches;
  `ModelData::optimized` skips re-optimization) and `CookTexture` looks in the pak, then the disk
  cache, then encodes (with a mounted pak this logs "not cooked into the pak").
- `DeserializeModelData` reads through `Core/BinaryReader.h` (the same bounds-safe reader as navmesh
  bake files): every read is checked against the remaining bytes, element counts (`Count`, `String`,
  `Array`, u64 prefixes) against the smallest serialized record before anything is allocated, and a
  failed read does not move. The cooker's adapter turns failures into "cooked model: truncated" /
  "bad element count".

## Packaging

Packaging lives in `Assets/Packaging.h` (`Core/Project` only reads and writes the project file).

- `PackageProject(project, player, out, error, report)`: copies the player as `<Name>(.exe)`,
  `shaders/` (incl. `shaders/source` for runtime material compiles) and the project file, replaces
  the loose `Content/` of an earlier package, removes old patches, cooks `Content.upak` (cache
  `Saved/Cache/Textures`) and writes `BuildReport.txt`. It fails on cook errors, on a build report
  or a stale patch that cannot be written / removed, or when the start scene / loading screen is
  not in the pak. Refused before anything is written: the project folder itself, a folder inside
  its `Content/`, a folder that contains the project, and a folder with a non-empty `Content/` that
  holds no earlier package (`Content.upak` / `BuildReport.txt`).
- `CookPak(project, out, error, report, options)`: only the content part (`UngineCook --pak-only`)
  with the same folder checks, stale-patch removal, build report, cancel handling and start-scene
  check; `PackageProject` uses it.
- The project name is a path component of the packaged game (`<Name>(.exe)`, the player's save
  folder): `Project::Load` falls back to the file name when `name` is not a valid project name
  (`IsValidProjectName`) and refuses the project when that is not valid either.
- `PackageProject(..., callbacks)`: optional progress (0..1 + step) and cancel poll, both on the
  packaging thread; `CookOptions::cancelled` is polled between model files, texture jobs and pak
  entries, a cancelled cook reports `kCookCancelled` and deletes its unfinished pak.
- **Signing:** `ProjectSettings::pakPublicKey` (hex Ed25519). Packaging then signs every pak with
  the private key from `UserConfigDirectory()/keys/<public key>.key` (hex seed; on POSIX created
  0600 with `O_EXCL` in a 0700 folder, the public key is set only after the seed was written
  completely; `CreatePakSigningKey` makes it, the editor's Project Settings → Pak signing too) or
  `PackageOptions::keyFile` / `UngineCook --key`. A missing or foreign key fails before anything is
  written.
- **Patches:** `PackagePatch(project, packagedDir)` cooks into `Patch.tmp.upak`, compares it with
  `Content.upak` + the existing `Patch_<n>.upak` (newest entry per path, by content hash and size)
  and writes `Patch_<n+1>.upak` with changed/new entries and deleted entries for removed files,
  signed like the base, plus the project file and `BuildReport_Patch_<n>.txt`; nothing is written
  when nothing changed. A full `PackageProject` removes old patches. The player and shaders are not
  patched.
- **DLC:** every folder `Content/DLC/<name>/` (`ProjectDlcs`) is left out of the base game and its
  patches; `PackageDlc(project, name, dir)` cooks it into `DLC_<name>.upak` (via a temporary file,
  signed like the base, `BuildReport_DLC_<name>.txt`). The player installs it by putting the file next
  to the game; a new version replaces the file. A DLC may use base files; base content that uses a DLC
  file is reported by the cook. The cooker's side is `CookOptions::dlc`. The Blueprint node **Is DLC
  Installed** asks for it (during development: the folder exists).
- **UngineCook** (`apps/cook`, console): `UngineCook <project> <out> [--pak-only | --patch | --dlc <name>] [--key
  <file>]` (`PackageProject`, `CookPak`, `PackagePatch`); exit 0 success, 1 arguments/project, 2
  cooking.
- The player mounts the content with `MountPackagedContent`: `<root>/Content.upak`, then
  `Patch_<n>.upak` in increasing n, all or nothing, each checked against `pakPublicKey` when set. The
  DLC paks follow; one that is broken, wrongly signed or holds files outside its own folder is skipped
  with a warning and does not stop the game. The
  editor shows the **Package report** window after *Build → Package project…* / *Package patch…*.

## Content import (editor)

The content browser imports GLB, glTF (with local URI dependencies), PNG/JPEG/KTX2 and
WAV/OGG/MP3/FLAC asynchronously into the current folder with unique names; previews (texture,
model wireframe + material swatches, audio waveform) are cached through the AssetManager. Moving and
renaming repair references in recognized saved formats (scenes, prefabs, Blueprints, glTF URIs, cues,
effects, materials, animation graphs, collider materials, level paths, Blueprint class paths) and in
the open scene. See [editor.md](editor.md).
