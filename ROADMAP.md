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
| 47b | The editor always connects to an open Timesaver (switch in the Edit menu) | Merged (PR #37) |
| 48 | AI logic: behavior trees and senses (sight, hearing, touch, damage, memory, team alarm, light and crouching) on top of the navigation, behavior window with list and boxes, ready-made guard | Merged (PR #38) |
| 49a | 2D and 2.5D games, part 1: cameras without perspective, sprites and their animation, figures in a plane, fixed player views, template 2.5D | Merged (PR #39) |
| 49b | 2D and 2.5D games, part 2: tile levels painted with brush, rectangle, fill and eraser, solid tiles, isometric pictures; templates 2D Platformer and 2D from Above | Merged (PR #40) |
| 50a | Editor comfort, part 1: automatic backup of unsaved work with recovery after a crash, start argument `--window <name>` | Merged (PR #41) |
| 50b | Editor comfort, part 2: themes, accent color, text size, window layouts, graphics settings per topic in the editor and in games | Merged (PR #42) |
| 50c | Editor comfort, part 3: own keys in the editor and in games, gamepad buttons for actions | PR #44 |
| 50d | Health, death, respawn and the attack of the player's figure; health nodes for Blueprints and a behavior box | Done |
| 50e | Own title bar with the three window buttons of the owner's other programs (confirmed 2027-01-01) | Done |
| 51 | Learning book: 28 chapters in German and English in the editor (points at the place, does the step) and as web pages | Done |
| 51b | Timesaver build-24: crash memory of the editor, zones for long steps | Done |
| 51c | From the owner's laptop: rings that are easy to take, jumps that reach an edge, steady frame rate on integrated GPUs | Done |
| 51d | Load window (processor, graphics card, stutters, table) and windows outside the editor for a second monitor, F3 display in games (owner decision 2027-01-01) | In review |
| 51e | Small editor wishes: play from the camera, what changed since saving, fast preview, views without light / only light, clearer Inspector | In review |

## Planned (owner decisions 2026-12-27)

The owner wants the features of Unity and Unreal that matter for games, for all genres, and answered 36
questions about them. One topic is finished and checked before the next one starts. The order below is a
proposal along the dependencies; the owner may change it before every phase.

| Topic | What | Owner's choices |
|---|---|---|
| 52 Room acoustics | Duller through walls by material, reverb from the real room, sound around corners, 3D sound for headphones; sound paths in the editor, symbols for deaf players in the game | In Ungine *and* as an own program (Acousticon, Rust, C interface): needs its own repository from the owner. Written only from published literature, see below |
| 53 Bounced light | Three methods to choose from per game: live on every PC, live with ray tracing cards, computed beforehand | All three; realistic and stylized looks, hardware target set per game |
| 54 Weather, camera effects | Clouds, rain, snow, course of the day; depth of field, motion blur, color grading | |
| 55 Upscaling, very detailed models | FSR or DLSS; LOD hierarchy per cluster (the DLSS license has to be checked first) | |
| 56 World building | Plants by rules and brush; roads, fences and rails along lines; rooms and houses without Blender; areas filled by rules; simple deforming of models; worlds of several kilometers with automatic loading | Several kilometers are enough |
| 57 Landscape | Generator steps wired as nodes, erosion to watch, climate zones, caves and overhangs, voxels (blocks and smooth, diggable) | Inside Ungine instead of an own program (WorldForge) |
| 58 Water and sand | Lakes, sea, rivers, swimming and buoyancy; water, sand and lava that really flow, as an effect in games and as a playground | |
| 59 Figures | Animations fit other bodies; body, clothes and hair kit; climbing and rolling; motion matching; lips move with speech; cloth and hair | Figures from the net, from the kit and from Blender; no motion capture for now |
| 60 Cutscenes | Timeline with camera, figures, sound and events | Only in the game, no video export |
| 61 Game kits | Weapons, abilities (health is there since 50d); inventory; quests and dialogs; saving anywhere - adaptable to different games; also a simple script language and Blueprints from a described wish | All three ways to write rules |
| 62 Vehicles, breaking things | Cars, boats, aircraft; objects break into prepared pieces | |
| 63 Multiplayer | On one PC (split screen), then 2-8 friends, servers for many players later | Servers later |
| 64 Platforms | Steam Deck, Android, browser | Android and browser need a second, simpler renderer |
| End of the list: program language | The program itself in German and English, at first in the computer's language (owner 2026-12-31: at the very end) | Switchable |
| End of the list | VR, film studio technology, robots, CAD, kernel anti-cheat, cloud services; a store for the games is not chosen yet | "At the end of the list", not dropped |

**Vercidium Audio:** the owner uploaded its SDK (1.12.1). Its license forbids putting it into an engine and using
it, or knowledge of its operation, for a similar product. The package is not used and not opened; room acoustics
are written from published literature. Its public MIT repositories (greedy meshing, texture streaming, terrain
from the vertex index) may be used with their notice.

## Candidates for future phases

Not scheduled; to be discussed with the owner:

- Verification on real hardware (GTX 1070 Ti, queue ownership transfer path) and on Windows (installer,
  file association, process launch) — highest priority, needs the owner's machine.
- Rendering: mip streaming, a deferred path, area lights.
- Paks: key rotation, an update client, DLC version checks.
- Known limitations per system are listed in [docs/limitations.md](docs/limitations.md).
