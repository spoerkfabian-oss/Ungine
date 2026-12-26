# Ungine roadmap

Each phase closes a documented engine gap as a verifiable, separately deliverable unit: one pull
request from `branch` (unless the owner asks to stack phases), with documentation updated in the same
PR. A phase is done only when the data format, runtime, editor/player path, error behavior and tests
exist.

## Rules for every phase

- Check existing interfaces first, then implement vertically: data format → runtime → editor/player →
  documentation.
- Record dependencies and acceptance criteria before starting; ask the owner about real ambiguities.
- No silent data-format breaks: new scene/asset fields are optional when reading.
- When a GPU or Windows runtime is not available, list the unverified paths when delivering.

## Completed phases

Phases 1–20 built the engine core, renderer, asset pipeline, physics, audio, editor, projects and
Blueprints (see [docs/history.md](docs/history.md)). The roadmap phases since then:

| Phase | Scope | State |
|---|---|---|
| 21 | Skeletal animation: glTF skins and clips, animator (clip, loop, speed, blend, root motion), GPU skinning with skin bounds, Blueprint nodes, animated banner in the Basic template | Merged (PR #11, repaired in #12) |
| 22 | Runtime UI: canvas/widgets with anchors and scaling, text/image/panel/button/checkbox/slider/progress bar, mouse/keyboard/gamepad navigation, Blueprint events, pause menu | Merged (PR #11/#12) |
| 23 | Content import and previews, reference repair on move/rename, safe delete | Merged (PR #11/#12) |
| A | Hardening: GPU tests for 21–23, randomized lifecycle audits and fixes | Merged (PR #13) |
| 24 | Level and area streaming: async scene loading, streaming volumes, Blueprint load/unload, UUID cross-references, async Open Level with loading screens, editor Levels window | Merged (PR #14) |
| 25 | Cooked builds: VFS + pak, cooker, `UngineCook`, packaged player; savegame versions with migration; options menu with input remapping | Merged (PR #15) |
| 26 | Physics and character tools: physics materials (per triangle via glTF materials), contact data and events, joints with limits/motors/breaking, ragdolls, character rotation/platforms/crouch/sliding | Merged (PR #16) |
| 27 | Audio: sound cues, voice priority and limits, snapshots, ducking, multi-ray occlusion with material absorption (HRTF deliberately left out) | Merged (PR #17) |
| 28 | Particles: module stacks, deterministic CPU simulation, sprites/meshes/ribbons, sub-emitters, collision, particle editor | Merged (PR #18) |
| 29 | Navigation: Recast/Detour tiled navmeshes per agent profile, runtime rebuilds, bake files, areas/links/obstacles, DetourCrowd agents, AI Blueprint nodes, editor tools | Merged (PR #19) |
| 30 | Animation state machines: `.uanim` graphs, blend spaces, layers with masks, notifies, IK (two-bone, foot placement, look-at, FABRIK), Fox example | Merged (PR #20) |
| 31 | TAA with motion vectors, clustered decals, Hi-Z SSR, height and volumetric fog | Merged (PR #21) |
| 32 | Terrain: CDLOD, splat layers with triplanar, holes, foliage, height-field physics, navmesh source, sculpt/paint tools with undo | Merged (PR #21) |
| 33 | Material editor: node-graph materials, instances, blend/shading models, world position offset, per-submesh overrides, runtime shader compilation | Merged (PR #22) |
| 34 | Nested prefabs and variants; undo for renderer/physics/project settings and the editor view | Merged (PR #23) |
| 35 | Blueprints: inheritance like UE (parent classes, defaults, overrides with Call Parent, Is A / Cast To), recursion, nested containers | Merged (PR #24) |
| 36 | Blueprints: latent nodes in functions, dispatcher signature checks, refactoring (rename in child classes, move to parent, class paths on move), ~55 utility nodes, async model loading | Merged (PR #24) |
| 37 | Installers per CI: release workflow building and testing the Windows setup + ZIP and the Linux TGZ, GitHub releases on tags | Merged (PR #24); NSIS fix in PR #25 |
| H2 | Hardening after an external audit (paks, cooks, malformed inputs, navmesh signatures) | Merged (PR #26) |
| 38 | Tools: undoable content delete (project trash), nav-link and IK-target gizmos, bone overlay, background packaging with progress and cancel | Merged (PR #26) |
| 39 | Paks: zstd per entry, Ed25519 signatures with a key per project, delta patch paks | Merged (PR #26) |
| 40 | Content: skinned-mesh LODs, morph targets, retargeting from animation sources; debug pass (sanitizers) and one-click releases | Merged (PR #27) |
| 41 | Rendering: contact-hardening soft shadows (PCSS), TAA upscaling (render scale), temporal AO | Merged (PR #27) |
| 42 | Hardening: findings of the 3x3 review (package A, runtime, renderer, editor), shared refactors, Windows GPU CI | Merged (PRs #27, #28) |
| 43 | Hardening: findings of the second review (content moves, audio streaming, upload failures, frame buffers, pinned CI), sun shadows default to 2048 | Merged (PR #29) |
| 44 | iGPU performance (cached far cascades, quality levels, dynamic resolution), editor tools, content, shadow Hi-Z, modern editor look (Roboto, icons, toolbar), self-updating app (MIT / Apache-2.0) | Merged (PR #29) |
| 44d | Meshlets / cluster culling | Merged (PR #31) |
| 44h | Simpler Blueprint editor: simple mode, ranked node search with common / recent nodes, icon toolbar, clearer nodes | Merged (PR #31) |
| 44g | Linux app package: `.deb` with menu entry, icon and self-update | Merged (PR #30) |
| 45 | Live profiling with Timesaver (`ENGINE_TIMESAVER`, `--profile`) | Merged (PR #32) |
| 45b | Moving around in the editor (camera without a held button, controls hint) and playing as a figure (Player Controller); five hardening points from an external bug list | Merged (PR #33) |
| 46 | Terrain generator in the editor: noise, thermal and hydraulic erosion, layer rules by height / slope / moisture, 2D map, heightmap / splat map / OBJ export (list of steps; node graph later) | Merged (PR #35) |
| 47 | Automation: command line `ungine-cli`, MCP server for AI assistants, remote control of the running editor | Merged (PR #36) |
| 48 | AI logic: behavior trees and senses (sight, hearing, touch, damage, memory, team alarm, light and crouching) on top of the navigation, behavior window with list and boxes, ready-made guard | In review (PR #38) |
| 49 | 2D and 2.5D games (flat pictures and / or 3D figures seen from the side); scope to be settled with the owner before it starts | Planned (owner request 2026-12-26) |
| 47 | Automation: command line `ungine-cli`, MCP server for AI assistants, remote control of the running editor | In review |
| 47b | The editor always connects to an open Timesaver (switch in the Edit menu) | In review |
| 48 | AI logic: behavior trees and senses on top of the navigation | Next (owner decision 2026-12-23) |

## Candidates for future phases

Not scheduled; to be discussed with the owner:

- Verification on real hardware (GTX 1070 Ti, queue ownership transfer path) and on Windows (installer,
  file association, process launch) — highest priority, needs the owner's machine.
- Rendering: mip streaming, a deferred path, area lights.
- Paks: key rotation, an update client, DLC version checks.
- Passed on by the owner's other sessions on 2026-12-26, to be confirmed with the owner: autosave with recovery
  after a crash; a timeline for cutscenes (camera, figures, sound with keyframes); the window buttons shared by
  the owner's apps instead of the system's title bar (Musiton, `window_bar.rs`).
- Known limitations per system are listed in [docs/limitations.md](docs/limitations.md).
