# Phase history

Each phase was delivered as one or more commits and, from Phase 24 on, as one pull request from
`branch` (merged by the repository owner after CI was green).

| Phase | Content |
|---|---|
| 1 | CMake, log, window, application loop, Vulkan context |
| 2 | Event bus, swapchain, renderer (frames in flight, resize) |
| 3 | Buffers, images, uploads (mips), bindless, pipeline builder, shader build, deferred release |
| 4 | Depth, input, fly camera, ECS, scene graph, glTF loader, SceneRenderer, transient allocator |
| 5 | ThreadPool, UploadQueue (transfer queue, timeline, ownership transfer), thread-safe bindless, AssetManager, first tests and smoke test |
| 6 | PBR, IBL from a procedural sky, HDR + tone mapping, skybox, frustum culling, test models |
| 7 | Cascaded shadow maps, bloom, primitives, `CreateModel` |
| 8 | Depth/normal prepass, GTAO, specular occlusion, histogram auto exposure, debug views |
| 9 | ImGui editor library (docking, viewport, gizmo, panels), GPU profiler, `RenderOutput` |
| 10 | Clustered Forward+ (point/spot lights, `KHR_lights_punctual`), light editing, heatmap |
| 11 | Spot/point light shadows in an atlas |
| 12 | UUIDs, JSON scenes, primitives as assets, GPU picking, outline, multi-selection, undo/redo, file dialog |
| 13 | Dirty transforms + change lists, dynamic AABB tree, shadow cache with a buddy atlas, raycasts |
| 14 | Jolt physics (bodies, colliders, characters, events, queries), editor Play/Pause/Step/Stop |
| 15 | GPU-driven rendering: geometry pool, GPU scene, compute culling with two-phase Hi-Z occlusion, indirect draws |
| 16 | Asset pipeline: staging ring, texture assets (BC7/BC5, KTX2 cache, texture table), reload/hot reload, LODs, asset browser |
| 17 | Fixes (swapchain maintenance, minimize, upload, caches), pipeline cache, sorted transparency, LOD fades, physics layers/CCD/interpolation, Blueprint visual scripting, UngineEditor with projects, UnginePlayer, templates, installers |
| 18 | Audio (miniaudio): sound assets, buses, 3D, reverb zones, occlusion, editor and Blueprint integration |
| 19 | Blueprints 2: functions, arrays, timers, debugger, instance variables, tags; prefabs; text overlay |
| 20 | Blueprints 3: enums/structs/maps, macros, libraries, interfaces, dispatchers, timelines, tweens, input actions, save games, construction scripts, Find/Collapse; GitHub Actions CI |
| 21 | Skeletal animation: skins, clips, animator, GPU skinning, skin bounds (PR #11) |
| 22 | Runtime UI and the player pause menu (PR #11) |
| 23 | Content import and previews, reference repair (PR #11; merged uncompiled, repaired in PR #12) |
| A | Hardening: GPU tests for 21–23, randomized lifecycle audits and their fixes (PR #13) |
| 24 | Level/area streaming, asynchronous Open Level with loading screens (PR #14) |
| 25 | VFS and pak files, cooker, `UngineCook`, savegame versions, game options (PR #15) |
| 26 | Physics materials, contact data, joints, ragdolls, character tools (PR #16) |
| 27 | Sound cues, voice priorities/limits, snapshots, ducking, multi-ray occlusion (PR #17) |
| 28 | Particles: module stacks, CPU simulation, sprites/meshes/ribbons, particle editor (PR #18) |
| 29 | Navigation: Recast/Detour tiles per profile, crowd agents, bake files, editor tools (PR #19) |
| 30 | Animation state machines, blend spaces, layers, notifies, IK; Fox template (PR #20) |
| 31 | TAA, clustered decals, SSR, height and volumetric fog (PR #21) |
| 32 | Terrain: CDLOD, splat layers, holes, foliage, physics/nav sources, sculpting tools (PR #21) |
| 33 | Node-graph materials with runtime shader compilation and per-material pipelines (PR #22) |
| 34 | Nested prefabs and variants, settings undo (PR #23) |
| 35 | Blueprints: inheritance, recursion, nested containers (PR #24) |
| 36 | Blueprints: latent nodes in functions, dispatcher signatures, refactoring tools, ~55 utility nodes (PR #24) |
| 37 | Installers per CI: release workflow with tested Windows setup/ZIP and Linux TGZ (PR #24, fix in PR #25) |
| H2 | Hardening after an external audit: pak/VFS paths, cook symlinks, malformed terrain/KTX2/cooked models, navmesh reload signatures |
| 38 | Tools: undoable content delete via `Saved/Trash`, nav-link and IK-target gizmos, bone overlay, background packaging with progress and cancel |
| 39 | Paks: format v2 with zstd per entry and BLAKE2b digests, Ed25519-signed paks with a key per project, delta patch paks |
| 40 | Content: LODs for skinned meshes, morph targets (import, GPU, animation, Blueprint, inspector), retargeted clips from animation sources |
| D1 | Debug pass: ASan/UBSan over all suites, TSan over the CPU suite (physics job closures fixed), one-click releases |
| 41 | Rendering: contact-hardening soft shadows (PCSS), TAA upscaling (render scale), temporal AO |
| 42 | Hardening after the 3x3 review: atomic writes, packaging guards, shared path / constant / system helpers, streamed audio thread, GPU suite on Windows CI |
| 43 | Hardening after the second review: open documents and terrains follow moves, sleeping stream thread, upload tickets that report failure, growing / shrinking frame buffers, pinned CI downloads, Release CI job, sun shadows default to 2048 |
| 44 | iGPU performance (cached far cascades, quality levels, dynamic resolution), editor tools, content (retargeting maps, material functions, GPU particles, custom materials everywhere), shadow Hi-Z, modern editor look with display scaling, self-updating app |
| 44d | Cluster (meshlet) culling of large meshes for the camera and the sun: frustum, back-facing cone, two-phase Hi-Z |
| 44h | Simpler Blueprint editor: simple mode (advanced sections and nodes hidden until used), node search with *Common* / *Recent* and word ranking, icon toolbar, node icons, colors per area |
| 45 | Live profiling with Timesaver: zones for frame, render passes, Jolt, Blueprints, UI and audio; `ENGINE_TIMESAVER`, `--profile` |
| 45b | Moving around: editor camera without a held button (WASD, arrows, wheel, orbit, pan, hint), playable figure in Play mode and games (Player Controller, Player Character), solid primitives; hardening of swapchain loss, presents at exit, upload tickets, handle generations and bindless limits |
| 46 | Terrain generator: recipe of steps (noise, island, levels, terraces, smoothing, thermal and water erosion) and layer rules in the `.uterrain` file, live preview, 2D map, presets, resolution change, export of layer weights and OBJ |
| 47 | Automation: one table of commands for the command line (`ungine-cli`), an MCP server and the remote control of the running editor; screenshots, `test_game`, player `--scene` / `--screenshot` |
| 48 | AI: behavior trees (`.ubt`) with a window that shows them as list and boxes, senses (sight with light and crouching, hearing, touch, damage), memory, team alarm, ready-made guard, Blueprint nodes and events, automation |
| 47b | The editor always connects to an open Timesaver (*Edit > Timesaver monitoring*) |
| 49a | 2D and 2.5D, part 1: cameras without perspective, sprites and their animation, figures and bodies in a plane, player views from the side, above and isometric, 2D views in the editor, template *2.5D from the Side* |
| 49b | 2D and 2.5D, part 2: tile maps (painting in the editor, solid tiles, navigation, flat and isometric drawing, nodes, `tilemap_edit`), templates *2D Platformer* and *2D from Above* |
| 50a | Editor comfort, part 1: automatic backup of unsaved work, recovery after a crash, `--window <name>` |
| 50b | Editor comfort, part 2: themes, accent color and text size, window layouts, graphics settings per topic in the editor and in games |
| 50c | Editor comfort, part 3: own keys in the editor (search, conflicts, Ungine / Unreal / Unity sets) and in games (figure, mouse, gamepad) |
| 50d | `Health` with death, falling over, respawn and removal; the figure hits what is in front of it and shows a health bar; Blueprint events and nodes, behavior box |
| 50e | The editor's menu row is the title bar: three buttons as in the owner's other programs, moving and resizing, switch back to the system's |
| 51 | Learning book: 28 chapters in German and English in the editor (points at buttons and menus, does steps that can be taken back) and as web pages; `asset_open` |
| 51b | Timesaver build-24: the editor keeps its last seconds for the case of a crash, long steps are measured |
| 51c | Own rotation rings with a wide grip, jumps that end just below an edge get onto it, dynamic resolution on from the start for integrated GPUs |
| 51d | Load window (every step of every thread, every GPU pass, stutters with their cause, table), windows that can leave the editor, F3 display in games |
| 51e | Small editor wishes: play from here, changes since saving, fast preview, views without light / only light, Inspector with the important values on top |

Details of each phase's verification are in [verification.md](verification.md); decisions and lessons
are in [MEMORY.md](../MEMORY.md).
