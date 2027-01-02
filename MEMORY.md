# Ungine — project memory

Leading handover file: current state, decisions, lessons and priorities. Technical details live in
[docs/](docs/README.md); working rules in [CLAUDE.md](CLAUDE.md). Update this file whenever the
project state materially changes.

- Last updated: 2027-01-01
- Repository: spoerkfabian-oss/Ungine, default branch `main`, working branch `branch`
- Version: 0.57.0 (`CMakeLists.txt`), licensed MIT OR Apache-2.0

## 1. Collaboration preferences

- Answer in German, short and to the point; work token-efficiently. Repository docs are in English
  (decided 2026-11-06).
- Before a task, ask about real ambiguities (short multiple-choice questions with a recommended
  option).
- Use and update this memory often.
- Review your own work and end with a self-review: "bereits behoben" (already fixed) / "noch offen"
  (still open).
- Deliver real Git commits (no ZIP archives).

## 2. Current state

- Phases 1–51e, the debug pass and the one-click release are merged
  (last: phases 51d/51e, PR #47; see [docs/history.md](docs/history.md)).
- Phase 41 Rendering: PCSS (`ShadowSettings::sunAngle`, `Light::sourceRadius`), TAA upscaling
  (`taa.renderScale`), temporal AO (`ao.temporal`). Shadow-view Hi-Z deferred (owner decision).
- **Phase 43** (owner request 2026-12-21, merged): fixes of the second team review of
  818cdcf..6250183 (27 findings, all confirmed by two reviewers): editor content operations, runtime
  (audio streaming, uploads, `GameSystems`), renderer cleanup and shared constants, CI/release
  pinning and test hygiene. See section 5, item 6.
- **Phase 44** (owner request 2026-12-22, "1+2+3+4", merged with phase 43 in PR #29), in parts:
  44a performance on integrated GPUs (cached far cascades, quality levels, dynamic resolution; done);
  44b editor tools (`AssetDocument` undo for the small asset windows, moves keep unsaved terrain edits,
  bone overlay in the anim-graph preview, DLC paks; done); 44c content (retargeting maps, material functions + switches, GPU particles, custom
  materials on particles, terrain and foliage, LODs for non-indexed meshes; done); 44d shadow Hi-Z
  (done) + meshlets (PR #31); 44e editor look (owner request 2026-12-23: Roboto, modern like Unreal; done, follows the display scaling);
  44f real app with self-update like the owner's Musiton (owner request 2026-12-23; done, see
  [docs/editor.md](docs/editor.md)): first release `build-43` checked 2026-12-23 (all files, checksums, Linux
  archive starts).
- **44g Linux app** (owner request 2026-12-23; the owner now uses **Zorin OS**, no longer Windows): `.deb`
  like Musiton's (`resources/linux/make-deb.sh`), entry "Ungine" with icon in the app menu, window class
  `Ungine`, self-update through `pkexec apt-get`. Needs Zorin OS 18 (glibc 2.38).
- **Meshlets (44d)**: compute cluster culling (`cluster_cull.comp`), tested against whole meshes frame by
  frame. Merged with 44h in PR #31. Not measured on a
  real GPU yet: ask the owner for the GPU table (Iris Xe) with "Mesh clusters" on and off.
- **44h simpler Blueprint editor** (owner request 2026-12-23: fewer buttons, easier node search, clearer
  nodes, beginner mode): simple mode on by default, see [docs/scripting.md](docs/scripting.md).
- **Phase 45 profiling** (owner request 2026-12-23): Timesaver client, off by default in own
  builds, on in the releases (owner decision), see [docs/profiling.md](docs/profiling.md). Fix the vendored header in the Timesaver repository, then copy it.
- **Phase 45b moving around** (owner request 2026-12-23, "Beides" + "Alle fünf"; merged, PR #33):
  moving around in the editor and playing as a figure ([docs/editor.md](docs/editor.md)), plus an external bug
  list (static analysis, U-xx). Verdicts: U-08 (presents at exit) and U-09 (failed swapchain) were real but
  rare; U-01 (shared upload tickets), U-02 (handle generation overflow), U-07 (bindless limits) theoretical;
  all five are secured. U-03 (dedicated transfer queue) stays unverified: no such hardware in CI. The list's
  findings in the owner's other repositories belong to the sessions working there.
- **Phase 46 terrain generator** (owner decision 2026-12-23): in the *Terrain* window of the editor, in C++, not a
  separate Rust program; list of steps first, node graph later (owner choice). Merged (PR #35); see
  [docs/terrain.md](docs/terrain.md). Open ideas: node graph, contour lines in the 3D view, glTF export,
  noise / erosion brushes, foliage rules.
- **Phase 47 command line, MCP and remote control** (owner request 2026-12-24: "add full cli/mcp support"; choices:
  open editor and files, switch in the editor that is off at first). See [docs/automation.md](docs/automation.md).
  Takes the player options, frame capture and `blueprint_edit` from PR #34 (a file-only version by another session),
  which is no longer needed.
- **Phase 48 AI logic** (PR #38; owner choices 2026-12-23 / 26: list *and* boxes for the same tree; sight, hearing, touch,
  damage, memory, team alarm, light and crouching; a ready-made guard). See [docs/ai.md](docs/ai.md). Further ideas,
  not decided: footprints or smell, noticing bodies and opened doors, distraction by thrown things, friend / foe
  relations between teams, flanking in groups.
- **Phase 49 2D / 2.5D games** (owner choices 2026-12-26: pictures *and* 3D figures, mixable; side, above, isometric; levels by
  painting tiles *and* placing freely; three templates). Two PRs: 49a cameras, sprites, figures, editor views, template 2.5D
  (branch `claude/bold-lovelace-90vtc8-2d`), then 49b tile levels and the templates 2D platformer and 2D from above.
  See [docs/2d.md](docs/2d.md). Ideas, not decided: slopes and platforms to jump through, tiles that choose their edges,
  animated tiles.
- **Phase 50 editor comfort** (owner choices 2026-12-27: one PR per topic, backup first, every 5 minutes): 50a automatic backup and
  `--window` (merged, PR #41); 50b look and graphics settings (same branch; owner 2026-12-30: ready-made themes plus an own color, ready-made
  and own window layouts, graphics topics in the editor and in games; PR #42); 50c own keys (PR #44: #43 was merged into the branch of #42 after that had gone to `main`; branch `claude/bold-lovelace-90vtc8-50c`, on top
  of #42; owner 2026-12-30: all shortcuts and the camera in one list, sets Ungine / Unreal / Unity, in games the figure's keys and gamepad
  buttons; a new shortcut is a `Keys::Command`, never a fixed key); German / English last (starts in the computer's language). After the merge of 50a write
  the first build number with `--window` into the Knowledge note (the Creative Hub waits for it).
- **Phase 50d health and the figure's attack** (owner 2026-12-26 "Ja, mit Leben"; 2026-12-31 "build on what the other session
  made, add yours where it fits"): `Health`, death, respawn, *Figure Attack*; see [docs/ai.md](docs/ai.md). It is the part that was
  left over from a second AI logic of phase 48, written at the same time by another session and not used. Lessons: before a
  phase look at the remote branches, the open PRs and the Knowledge note; push every commit at once (this phase was lost with a
  cloud container and written twice).
- **Phase 50e title bar** (owner confirmed 2027-01-01): the menu row is the title bar with the three buttons of Musiton
  (`window_bar.rs`), `WindowBar` + `WindowFrame.cpp`; *Edit > Appearance > Title bar* brings the system's back. Not tried on
  Windows and GNOME (Zorin OS) yet.
- **Phase 51 learning book** (owner choices 2026-12-31: German *and* English from the start; all features, as a tutorial; both buttons,
  one shows the place, one does the step; editor and web page): 28 chapters, see [docs/learning-book.md](docs/learning-book.md).
  The examples of the chapters are played in the real editor before they are written down (that found pushes of just spawned
  entities being lost). The web pages are not published anywhere: ask the owner first. The translation of the program itself comes at the very end
  of the list. New features also need their paragraph in the book.
- **After phase 49** (owner 2026-12-27, 36 questions about the features of Unity and Unreal): the table in
  [ROADMAP.md](ROADMAP.md). One topic after the other, all genres. The Vercidium Audio SDK must not be used or looked into
  (license); its public MIT repositories may.
- Agents only when necessary, then Sonnet (owner rule 2026-12-24); one reviewer per phase before its PR is enough.
- **Phase 47b Timesaver always on** (owner decision 2026-12-24, for all of the owner's apps): the editor offers itself to
  Timesaver at every start, switch in the Edit menu; not in games made with Ungine. Client copy: Timesaver build-24.
- **Phase 51b crash memory** (owner "Ja" 2027-01-01): with the same switch the editor keeps its last seconds on disk for the case of a
  crash; long steps have zones with fixed names, see [docs/profiling.md](docs/profiling.md). Not in games.
- **Phase 51c** (owner feedback 2027-01-01, Basic template on the Iris Xe): `RotateGizmo` instead of ImGuizmo's rings (8 px, hardly
  possible from the edge); jump onto the 1.5 m cube worked in 42 of 72 tries, now always (`StepCharacters`); maximized viewport 60 FPS
  still, about 30 moving: not reproduced as more work, dynamic resolution is on for integrated GPUs. Lesson: measure
  CPU time without the validation layer (it made moving objects look 10 ms expensive).
- **Phase 51d Load window** (owner decision 2027-01-01): all windows can leave the editor; shows only Ungine itself (the whole computer is
  SysMon's job); stutters, pause and history, CSV, F3 in games. Measuring points are now `PROFILE_ZONE` / `PROFILE_WAIT` (Timesaver and
  the Load window). Lesson: ImGui's Vulkan backend keeps the pointer to the color formats for other windows (a local one gives
  dark colors), and it is never told when the window manager moves a window.
  It also used swapchain images before acquiring them: only the newer validation layer of the Windows CI reports that, so the backend
  is patched in `Dependencies.cmake`. On the small screen of that CI menus became windows of their own: off in tests.
  Flaky `Editor_LearningBook*` on both CIs: a smoke's window took the desktop focus between press and release, ImGui then releases
  everything. Since then simulated input ignores the desktop focus (`Editor::SimulateMouse` / `SimulateKey`).
- **Phase 51e small editor wishes** (owner "Ja" 2027-01-01): play from here, changes since saving, fast preview, without light / only light,
  Inspector with *More* and remembered folds. `m_SavedText` is the scene's text after opening, not the file (older files lack fields).
- **Narrow windows** (found while taking the README's pictures): at a normal width the brushes *Flatten, Paint, Holes, Foliage* and
  *Export...* of the Terrain window lay beyond its edge, like the hints of 13 components. `Ui::SameLineIfFits` and `Ui::Hint` (grey,
  wrapping) are the way to write such rows; `Editor_NarrowWindowsShowEverything` measures every component, `Renderer` with all sections open.
- **Repairs from the code audit 2027-01-01** (static reading by another AI, findings U-xx; every finding is checked in the code first, only
  reachable ones are repaired, each with a test that fails without the repair): undo that fails, *Apply to prefab* (U-29 to U-31), restore and
  load (U-07, U-16, U-24), End Play on destroy (U-41), leftovers of ended scripts (U-37, U-38, U-40, U-73), audio input (U-78 to U-80),
  numbers in files (U-13 to U-15, U-32, U-34, U-47), model paths and shader includes (U-01, U-02, U-04 to U-06), pictures (U-84),
  timelines (U-60). Not reachable: U-22, U-23, U-28, U-44, U-46. Engine-internal contracts that only an `assert` guards and that no caller breaks are left
  as they are (U-12, U-86, U-87, U-89, U-91, U-93), as are missing upper limits for the owner's own files (U-03, U-09 to U-11, U-18, U-19, U-26, U-27, U-33,
  U-35, U-36, U-39, U-42, U-61, U-70 to U-72, U-81 to U-83, U-90, U-96, U-99). Very rare: U-17 and U-21 (need a component that throws while it is read, the reader does not), U-20, U-48, U-49, U-51 to U-53, U-55, U-63, U-65, U-88, U-92, U-95.
  Lesson: refusing in a redo must return false, a test expected `Redo()` to report success for it.
- **Wishes relayed by the Creative Hub session 2027-01-01** (to be settled with the owner): README in the suite's layout: **done** (owner said yes; `README.md` + `README.de.md` change together, the manual is
  `docs/GUIDE.md`, pictures and how to take them: `docs/images/README.md`);
  clearer selection, stronger picture with the default light (look first; existing scenes must not change unasked); repository
  description and topics (show them to the owner, enter only after a yes). An audit by another AI (unchecked) names allocations per frame in
  `GpuScene::Update`, `AnimGraphPlayer::Update`, `GatherDraws`, `TextOverlay::Render`: change only what shows in a measurement.
  **Measured 2027-01-02** (Basic template in the player, Debug, 300 frames): Ungine makes about 540 allocations of together 52 KB per frame, most in
  `GpuCulling::RecordDraw` and the physics step; the named functions are not among the largest. Nothing to repair. The other 12 MB per frame come from
  lavapipe and the libraries. A scene with many animated figures was not measured.
- **Creative Hub** (owner's launcher, built in another session, repository Creative-Hub) wants a `build.txt`
  with only the build number next to the program in every package: `bin/build.txt` since phase 45b.
- Every push to `main` publishes the release `build-<n>`; named versions with the one-click workflow. The
  owner's two old releases (`Alpha`, `v1.0.1-alpha`) are empty prereleases, left alone.
- Next phases: not scheduled; candidates in [ROADMAP.md](ROADMAP.md). Ask the owner first.

## 3. Git and delivery rules

- Work on `branch`; bring it up to date with `main` before new work (fast-forward or merge); never push
  to other branches. `claude/friendly-mccarthy-33nhl0` is an old merged branch — do not reuse it.
- One PR per phase from `branch`; drive it until CI (GCC, Clang, MSVC, GPU suite, release workflow when
  packaging changes) is green; the owner merges; the next phase starts after the merge. Stacking on an
  open PR only when the owner says so.
- Never merge (or recommend merging) with red or running CI. PR #11 (phases 21–23) was merged red and
  broke `main`; PR #5/#6 likewise. Branch protection with required checks is recommended.
- Commit messages and PRs carry no model identifiers.

## 4. Pitfalls and lessons

- The CI runs the GPU suite and the program smokes on **one** display: another program may have the focus, then
  `glfwSetCursorPos` does nothing and the real pointer rests on any window. The test window does not lie in the corner of the
  screen (as on Windows), so a mix-up of places on the screen and in the window shows on Linux, too.
- Dear ImGui: choose the visible tab of a new dock layout with the node's `SelectedTabId` (`BuildLayout`), not with
  `SetWindowFocus`: focus reaches one window per frame, and closes popups and takes keys from whoever has them (found by the full
  GPU suite, not by the new test alone).
- The Windows runner's screen is about 1024x768: the editor window in GPU tests is smaller there than asked for, and floating
  windows cover most of the viewport. Click where nothing can float, and try new editor tests with a 1024x700 window, too.
- A PR on top of another PR's branch: change its base to `main` before the owner merges it. #43 was merged into the branch of #42
  after #42 was in `main`, so its work was missing there and needed PR #44. Better: open PRs only against `main`.
- Cloud containers can be reset between turns: push every local commit right away (at least to the
  session branch). Phase 41 existed only locally once and had to be replayed from the session transcript.

- `Editor_RuntimeUiInPlayMode` failed twice on Windows CI (slider value, 0b57f21 and b5ab2db) and passed on a
  re-run. Not explained yet; perhaps the runner's real mouse cursor. Look into it when it returns.

Rendering and shaders
- Pictures cut out of a sheet: choose the mip level in the shader (`textureLod`). Clamping the position is not enough with
  `textureGrad` and an anisotropic sampler, which also samples beside it (tile colors bled on Windows CI with Mesa 26.3, not with 25.2).
- To reproduce a failure of the Windows CI's newer Mesa on Linux: `micromamba create -c conda-forge mesa-lavapipe=26.3` in a scratch
  folder, then `VK_DRIVER_FILES=<env>/share/vulkan/icd.d/lvp_icd.x86_64.json`.
- lavapipe: in compute shaders a `buffer_reference` read inside a branch that no invocation takes still reads
  (null pointer, crash). Mask arithmetic, and `if` instead of `?:` for reads that may be invalid.
- ImGui draws into an sRGB target: colors for panels go through `Ui::Rgb` / the linearized style.
- Fixed lengths in the editor UI go through `Ui::Px` (display scaling). To test: `UNGINE_UI_SCALE=1.5`, or
  `xvfb-run -s "... -noreset"` with `Xft.dpi: 144` set through `xrdb`.

Build and CI
- `cmd.exe` does not take a quoted `"/c"` for a switch: `RunProcess` quotes only arguments that need it.
- Windows threads have 1 MB of stack (Linux 8 MB): no large buffers on the stack of worker threads.
- The Windows CI runner is elevated: the Vulkan loader ignores `VK_DRIVER_FILES`/`VK_ADD_LAYER_PATH`
  there, so drivers and layers are registered in `HKLM\SOFTWARE\Khronos\Vulkan`. Ubuntu's glslc is
  older than the Windows SDK's: SPIR-V differences (e.g. demote for `discard`) only show on Windows.
- Compile the real targets with production warning flags; `-fsyntax-only` misses
  `-Wunused-function` (ValidPhysicsScale incident).
- `Editor_AnimationGraphWindowAndPlay` failed on CI twice (97e3700, 6a544ca) and never locally. Cause (2026-12-27): the click
  that selects a bone also took hold of its gizmo, and a pointer that left the window made ImGuizmo compute NaN, which went
  into the transform. Both fixed, the test reproduces them. Results of ImGuizmo go through `FiniteMatrix`.
- MSVC-only failures seen repeatedly: C4458/C4456 shadowing (also a local in a nested `Impl` hiding a
  member of the outer class, e.g. never name a local `settings` in `PhysicsWorld.cpp`), C4505 unused
  functions, `fs::path` has no implicit conversion to `std::string` (use UTF-8 strings + `PathFromUtf8`),
  non-`noexcept` moves of standard containers break the ECS component concept (use `FlatMap`), Windows
  temp paths in short form (`RUNNER~1`) — compare paths with `fs::equivalent`, `Json == std::string_view`
  is ambiguous (compare as `std::string`). Before pushing, scan
  changed files with `-Wshadow` via `build/compile_commands.json`.
- CI runs all GPU cases in one process: a case that changes the window size must set 320 x 240 again. To check
  the order, name several cases at once: `EngineGpuTests Editor_RemoteControl,Render_CustomMaterials`.
- Smoke tests need `xvfb-run -a ctest …`; without a display they fail instantly.
- Run `EngineGpuTests` from `build/`: editor tests without a project write into the working directory
  (e.g. `Terrains/`), which pollutes the repository root.
- CPack: values with backslashes (NSIS registry commands) need `CPACK_VERBATIM_VARIABLES ON`. NSIS can
  be tested on Linux (`apt install nsis`, mini project with `set(WIN32 TRUE)`).
- The release workflow runs only on main, tags, manual runs and PRs touching packaging files.

Vulkan and lavapipe
- llvmpipe loads speculatively from buffer references even when a loop runs zero times → never pass
  address 0 for lists read in loops (use a dummy element).
- New buffers can reuse memory of destroyed ones; sync validation does not always see the fence wait in
  between. The first fill / copy into them needs a source scope with the transfer stage and
  `TRANSFER_WRITE` (intermittent WAR/WAW reports in the GPU suite, only under load).
- Reused staging/readback memory needs execution barriers (sync-validation WAR); a swapchain pass that
  loads the image needs READ in the acquire barrier.
- Newer glslc turns `discard` into OpDemoteToHelperInvocation; shaders target `vulkan1.3` and the
  device enables `shaderDemoteToHelperInvocation` (dab41fc).
- TAA jitter breaks pixel-exact comparisons → disable TAA in such tests. Fog history must reset on
  settings changes.
- Push constants must be re-pushed after switching from a depth-only to a fragment pipeline (lavapipe).

Engine
- Jolt objects (group filters, materials) must be created after `AcquireJolt` (allocator registration)
  and released before `ReleaseJolt`. Jolt constraint body order: body 1 = B, body 2 = A. Height-field
  holes are per vertex (a sample is removed only if all four cells are holes).
- `OptimizeMeshes` must remap skin influences when reordering vertices (Phase 21 bug found in Phase 30
  by looking at a screenshot) — look at a screenshot of every new model.
- Foliage mesh frames must be rotations (otherwise lighting is mirrored).
- Detour `findRandomPointAroundCircle` can return points outside the radius (retry).
- Paths stored in assets must stay relative across folders (`../`), otherwise packaged games break.
- Prefab fuzzing can grow exponentially; caps exist (≤ 300 entities, Apply only ≤ 24).
- Untrusted binary readers: check `offset > size || len > size - offset` (never `offset + len`), do
  block math in 64 bits, and check element counts against the smallest serialized record. Cooked
  models bypass `cgltf_validate`, so they validate index values themselves.
- Navmesh source signatures are stored in `.unav` bake files: only use values that are stable across
  sessions (content hashes, not asset revisions).
- Prove "no huge allocation" with `AllocationProbe` (tests) instead of relying on a crash.
- Animation poses may be longer than the node list (morph weights after the nodes,
  `AnimationPoseSize`): never size a pose with `nodes.size()`; loops writing node transforms stop at
  `nodes.size()`.
- Non-indexed glTF meshes (the Fox) get no LODs: every edge is an open border for the simplifier;
  test LODs with indexed meshes (e.g. `MakeCapsule` + a skin).
- Cluster culling is on by default (`culling.clusters`): tests that count triangles or draws of whole
  levels (LOD tests) switch it off, or they count culled clusters.
- UI tests: the node search places the new node where the right click was; a second right click there
  opens the node's menu, not the search.
- GPU append buffers: never take an index back (`atomicAdd` + undo leaves gaps for whoever reserved in
  between); reserve on a second counter that may be undone, then take the index (`EmitClusters`).
- Model data that must follow vertices (skin influences, morph deltas) has to be remapped wherever
  the optimizer reorders vertices.
- Pak decompression bombs: the writer stores entries raw beyond 1:1024 and the reader refuses larger
  claimed sizes before allocating; digests are checked before zstd runs. FNV is not a security hash:
  signatures rely on the per-entry BLAKE2b digests in the signed index.
- GTAO with a single slice per pixel is biased dark (the per-slice estimate clamps at 1 far more
  often): temporal AO keeps at least 2 slices. TAA upscaling: output pixels are unjittered, so the
  sky reprojection must remove the jitter, and the variance box must come from a neighborhood that
  does not move with the jitter (both caused periodic flicker with 8 jitter phases).
- Jolt's barrier waits for jobs, not for engine closures that run them: `EngineJobSystem` drains
  its own queue in `WaitForJobs` (TSan found closures racing with the next update). Verify
  threading changes with the TSan build (docs/build-and-test.md).

Editor and tests
- GCC 13 crashed (ICE) on a designated-initializer `EditCommand` with lambdas while `History.h` was
  not included (incomplete type): include the header and build the command field by field.
- GPU tests that click on something small in the viewport need a large window (the default
  viewport is ~190x130 px); restore the old size afterwards, the window is shared by all tests.
- Always pair `PropertyRow` with `PopID` (ImGui ID stack assert). ImGui 1.92.9 swapped `AddRect`
  thickness/flags. Re-fetch component pointers after operations that may reallocate pools
  (e.g. `AssignMaterial`).
- Test editors use `.layoutFile = {}`; the GLFW window must be large enough for floating windows;
  under Xvfb the cursor lags one frame.
- A crash in the GPU suite may be reported after the wrong test (stdout is buffered in a pipe) — use
  ASan (`-fno-sanitize=vptr`, glslang has no RTTI) to find it. Never call `begin()`/`end()` on two
  different temporaries.

- `Illegal instruction` in a GPU test at the first pipeline: lavapipe's code cache comes from another CPU (the
  container moved). Use a fresh `MESA_SHADER_CACHE_DIR`; it is no engine fault.
- A script event may destroy its own entity: read the parent (or anything else needed for the next step of a loop)
  *before* firing.

## 5. Audit priorities

Covered so far by randomized lifecycle tests (`tests/LifecycleTests.cpp`, GPU `Asset_LifecycleStress`)
and targeted tests. Still open:

1. Real hardware: GTX 1070 Ti with validation + synchronization validation, the dedicated transfer
   queue / ownership transfer path, real performance. (Needs the owner.)
2. Windows runtime: process launch, command-line parsing, Unicode paths, installer (file association,
   shortcuts, uninstall), Build & Run, packaged player. (Needs the owner.)
3. Blueprint runtime: debugger state after recompilation, Open Level in the middle of a chain.
4. Asset lifetime: shutdown with pending asset jobs under ASan for the newer tests; simultaneous
   reload + release.

5. 3x3 team review of 7ef2251 (renderer, runtime, editor/tools; each finding confirmed by two reviewers).
   Fixed (818cdcf, f264386, 4a8b128, each with a regression test): atomic writes for every writer incl.
   the pak signing key; project name validation; `PackageProject` no longer wipes foreign folders;
   `--pak-only` guarded; smokes with `FAIL_REGULAR_EXPRESSION`; unchecked `modelNode` (RecordModelNode);
   cooked model cross references; duplicate emitter names looping; damaged save slots throwing out of
   `ScriptSystem::Update`; mistyped scene fields failing the level (a mesh without a file still fails on
   purpose); shadow resolution (16..4096); NaN/Inf into Jolt; `ResetHistory` keeps SSR history;
   `UnloadAll` iterator invalidation (the test shows it only under ASan).
   Editor findings fixed (8192994, ce886ef): rename/move/delete respect open asset-editor documents;
   the Rename popup uses `RelocateContentAsset`; folder moves fix outward relative references; asset
   editors own Ctrl+Z/Y/S (no test: no key simulation); `path::string()` → `PathToUtf8` (Windows only,
   unverified on Windows).
   Renderer findings fixed (855a3c7 and the follow-up): transient spill buffers instead of a throw at
   8 MB; mid-frame texture-table entries reach the current frame's copy; a failed upload no longer
   poisons its batch (GPU `Upload_InjectedFailuresKeepTicketsHonest`, via upload failure injection);
   the CPU culling path grows bounds by material `maxDisplacement` (Render_CustomMaterials) and picks
   LODs from the grown bounds like the GPU path (Render_DisplacedLodSelection).
   Low findings (rebuilt from the review report and the phase-42 WIP patches on
   `claude/friendly-mccarthy-33nhl0`, 7d290e4), fixed: Jolt body values (negative/NaN damping,
   friction, restitution, mass, gravity) and non-finite character transforms; script transform nodes
   refuse NaN; terrain raycast hang (far origin) and truncated terrain files; navmesh bake reader
   (shared `BinaryReader`, damaged tiles; its test also passes without the change - the old reader was
   safe on 64-bit); anim graph mask parents; save entries with a mistyped `type`; shader cache files
   (header + checksum, unique temporaries); particle assets leased (`AssetLeaseCache`); terrain brush
   uploads rectangle-sized; cull dispatch over x/y (`DispatchGrid`); Blueprint pin sound paths follow
   renames; safe cross-volume content moves (no test: needs a failing removal, impossible as root);
   streamed audio decoded on a streaming thread (`SoundStream`); CI runs once per PR push; release
   publishes with `gh` and only tags on main; doc drift (frame order, ResetHistory, geometry pool).
   WIP refactors taken over on the owner's request (PR #28): upload failure injection (found two
   real bugs: tickets of a discarded batch read as ready; a failed batch waiting behind one in flight
   was submitted), `Frustum::Expanded` for the CPU BVH query of displaced meshes, decal textures on
   `AssetLeaseCache`, `AssetPaths` (one list of stored paths) with undoable content moves and
   `DocumentRewrite` (open documents keep unsaved edits across a move; it replaced the 8192994
   close/reopen design), `GameSystems` for the three apps, `engine_shared.h` constants. The Windows
   CI job now also runs the GPU suite and smokes on Mesa lavapipe (mesa-dist-win + LunarG runtime
   loader). Still without a failing test: cull `DispatchGrid` (static_asserts; > 4M draws needed),
   restore after a half-failed cross-volume move (root ignores permissions). Audio streaming is covered
   by `Audio_StreamRingBuffer` and `Audio_StreamedVoiceMatchesDecoded` (new API, no "before" to fail).
   The first Windows GPU runs found two real Windows-only bugs, fixed: the current SDK's glslc
   compiles `discard` to OpDemoteToHelperInvocation (feature now enabled at device creation; every
   shader module failed validation), and the content import worker kept a 1 MB buffer on its stack
   (Windows threads have 1 MB: every import crashed the editor). A third one also affected Linux:
   content moves compared paths lexically while the AssetManager keeps weakly_canonical ones, so a
   project opened through an 8.3 short name or a symlink lost its model references on a move
   (`RelocateReference` canonicalizes now; the test opens its project through a symlink on Linux). Test executables print the running
   case and a symbolized stack on a Windows crash (`tests/CrashReport.cpp`).

6. Second team review of 818cdcf..6250183 (three reviewers, 27 findings, each confirmed by all). Fixed in
   phase 43, with regression tests unless noted:
   - Editor: open documents moved together with their files kept old absolute paths; redo of a delete
     closes reopened documents; one keep-alive model reference per move; names Windows cannot store
     are refused; `.uterrain` paths follow moves (completeness test per document type).
     Known gap: a terrain open with unsaved edits is not relocated in memory.
   - Runtime: short looping streams; the streaming thread sleeps on an atomic signal; tickets cover a
     batch range (`IsFailed`, `IsSettled`); `GameSystems` lives in `Engine/Game`, its teardown test
     fails with a reversed order. No test: the AssetManager "upload failed" path.
   - Renderer: the frame's texture table grows past 1024 mid-frame entries; transient buffers shrink;
     sampler, particle, cull-stat and light-cull constants in `engine_shared.h`.
   - CI: actions pinned by SHA, SDK / runtime / Mesa by SHA-256, gcc Release job, MakeSounds.

## 6. Decision log (owner decisions)

- 2026-10-05: work on `branch`; plan A → 24 → 25 → 26 → 27 → C phases; one PR per phase.
- 24: additive sub-levels via volumes or Blueprint; async Open Level with a UI-canvas loading screen;
  editor Levels panel with previews (edit by opening the file); cross-level references by UUID.
- 25: one uncompressed pak (index + hashes; KTX2 textures, binary meshes, rest raw); everything from
  `Content/`; project save version with a Migrate Save Game event, newer slots refused; built-in options
  menu with remapping, saved per user.
- 26: joints as a component (Fixed/Hinge/Slider/Ball/Distance/Cone/6DOF) + ragdolls; per-triangle
  materials as `.uphysmat` per glTF material; contacts with point/normal/impulse/velocity/surfaces + Hit
  and Persist events; character rotation modes, platforms, crouch, sliding, push strength.
- 27: cues as `.ucue` wherever a sound path is accepted; priority 0–255 with stealing + per-cue/bus
  limits; snapshots + sidechain ducking; multi-ray occlusion with absorption; no diffraction, no HRTF.
- C phases (2026-10-14): 28 particles → 29 navmesh → 30 animation → 31 rendering → 32 terrain →
  33 materials → 34 nested prefabs + settings undo, one PR each.
- 28: modular emitter stacks, CPU simulation with jobs (not GPU), sprites/meshes/ribbons, sub-emitters,
  physics-raycast collision, unlit + emissive.
- 29: Recast/Detour tiled navmesh with runtime rebuild, DetourCrowd (direct or via character), agent
  profiles in the project (one navmesh each), areas/costs, off-mesh links, TileCache obstacles, baked
  `.unav`, full editor tools.
- 30: `.uanim` state machines, 1D/2D blend spaces, layers + masks, notifies, IK (two-bone, foot, look-at,
  FABRIK); Khronos Fox as test/template model.
- 31: TAA with motion vectors (no upscaling/FXAA), clustered decals, Hi-Z SSR with temporal
  accumulation, height + froxel volumetric fog with fog volumes.
- 32: CDLOD terrain, Jolt height field, navmesh source, 8 splat layers with sculpt/paint undo, foliage,
  heightmap import/export, holes, triplanar.
- 33: node-graph materials with generated GLSL, instances, blend/shading models, WPO with velocity,
  per-submesh overrides; glTF materials stay the default.
- 34: nested prefabs with per-level apply, variants; undo for renderer/project/physics settings and the
  editor view (camera only for jumps); asset windows keep their own undo.
- 35–37 (2026-11-03): Blueprint inheritance like UE + recursion + nested containers; latent nodes in
  functions + dispatcher checks + refactoring + utility nodes; CI-built installers (NSIS setup + ZIP,
  Linux TGZ). 36 and 37 stacked on PR #24 at the owner's request.
- 2026-11-06: documentation in English; `CLAUDE.md` becomes an index with rules, technical reference
  split into `docs/`; pages for the non-code folders in `docs/folders/` (owner: all docs in one place); stacked on PR #25.
- 2026-11-09: external audit — verify every finding, fix the real ones, one hardening PR.
- 2026-11-09: phase 38 = Tools (content delete undo, nav-link/IK gizmos, bone overlay, packaging
  progress), stacked on PR #26.
- 2026-11-16: phase 40 Content first (complete: morph nodes/inspector and retargeting), then a debug
  pass over the whole engine, then a one-click GitHub release; phase 40 as its own PR after #26.
- 2026-11-09: phase 39 = Paks, stacked on PR #26: zstd per entry; Ed25519 via Monocypher with the
  private key per user outside the repo (`UserConfigDirectory()/keys`), public key in the project;
  delta patch paks (`Patch_<n>.upak`) over the shipped base.
- 2026-12-21: fix all findings of the second team review, refactors included (phase 43).
- 2026-12-22: sun shadow default 2048 instead of 4096 (owner's Iris Xe: 8.6 ms of the GPU frame at any
  window size); scenes that store 4096 keep it.
- 2026-12-22: phase 44 = all four candidate areas (iGPU performance, content, editor tools, shadow Hi-Z
  + meshlets), delivered into PR #29 instead of a new PR.
- 2026-12-23: "mit+apache" = Ungine itself is dual-licensed MIT OR Apache-2.0, as Musiton is (the owner can
  still object before PR #29 is merged). Self-update of the installed editor only; curl and tar of the system
  instead of an HTTP library.

## 7. Merge log

| PR | Content | Merge |
|---|---|---|
| #11, #12 | Phases 21–23 (merged uncompiled) and their build repair (32ea260, 5e62aec) | 2026-10-05, 181cfc6 |
| #13 | Phase A hardening | 2026-10-06 |
| #14 | Phase 24 level streaming | f9a1699 |
| #15 | Phase 25 cooked builds, savegames, options | 4c58715 |
| #16 | Phase 26 physics tools | 2026-10-12 |
| #17 | Phase 27 audio | 8377582, 2026-10-14 |
| #18 | Phase 28 particles | fde7c2f, 2026-10-15 |
| #19 | Phase 29 navigation | fa23918, 2026-10-22 |
| #20 | Phase 30 animation | 2026-10-25 |
| #21 | Phases 31 + 32 rendering, terrain | 83cdfcb, 2026-10-27 |
| #22 | Phase 33 materials | 2026-11-02 |
| #23 | Phase 34 nested prefabs, settings undo | 2026-11-03 |
| #24 | Phases 35–37 Blueprints, installers | fc5e213, 2026-11-05 |
| #25 | NSIS fix + documentation overhaul | c917f0a, 2026-11-09 |
| #26 | Hardening after the external audit (BUG-002…008) + phases 38 (tools) and 39 (paks) | e781101, 2026-11-09 |
| #27 | Phases 40 + 41, debug pass, one-click release, 3x3 review fixes (package A + hardening) | a90a1e3, 2026-12-20 |
| #28 | Remaining 3x3 review fixes and refactors, Windows GPU CI on lavapipe | f001be4, 2026-12-21 |
| #29 | Phases 43 + 44 (second review, iGPU performance, tools, content, shadow Hi-Z, look, self-update) | 2026-12-23, 0b57f21 |
