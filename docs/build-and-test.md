# Build, run and test

## Requirements

- CMake ≥ 3.25, a C++20 compiler (MSVC 2022, GCC 13, Clang), the Vulkan SDK (for `glslc`) and a
  Vulkan 1.3 driver. All libraries come through FetchContent.
- Linux packages: `glslc libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev
  libxkbcommon-dev`; for headless runs `mesa-vulkan-drivers vulkan-validationlayers xvfb`.

## Building

```
# Windows (Visual Studio 2022; start project: UngineEditor)
cmake -B build -G "Visual Studio 17 2022"
cmake --build build --config Release

# Linux
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DGLFW_BUILD_WAYLAND=OFF
cmake --build build
```

Options: `-DENGINE_GPU_TESTS=ON` (GPU tests and smoke tests in CTest), `-DENGINE_WARNINGS_AS_ERRORS=ON`
(`-Werror` / `/WX` for engine targets only), `-DENGINE_PACKAGE_VERSION=…` (package version, default
the version in `CMakeLists.txt`), `-DFETCHCONTENT_BASE_DIR=…` (share downloaded sources).
For sanitizer builds use separate FetchContent binary folders
(`-DFETCHCONTENT_BASE_DIR=<build>/_deps -DFETCHCONTENT_FULLY_DISCONNECTED=ON
-DFETCHCONTENT_SOURCE_DIR_<DEP>=.deps/<dep>-src`) and `-fno-sanitize=vptr` (glslang has no RTTI).

Sanitizer runs (debug pass, 2026-11-17; repeat after threading or lifetime changes):

- ASan/UBSan (`-fsanitize=address,undefined -fno-sanitize=vptr`): `EngineTests` with
  `LSAN_OPTIONS=suppressions=tests/sanitizers/lsan.supp` (PulseAudio and `dlopen` initialisers
  leak), `EngineGpuTests` and the smokes with `ASAN_OPTIONS=detect_leaks=0` (the Mesa driver leaks
  from an unloaded module, no engine frames).
- TSan (`-fsanitize=thread`, CPU suite only): `setarch -R build-tsan/tests/EngineTests` (ASLR off, as in
  the recorded run).
- `tests/AllocationProbe.cpp` replaces every `operator new/delete` form; replacing only some of
  them makes ASan report alloc-dealloc mismatches.

## Apps

| Command | Purpose |
|---|---|
| `UngineEditor [project.ungineproj] [--window NAME] [--frames N]` | Editor; without a project the project browser opens. `--window terrain` brings a window to the front ([editor.md](editor.md)). Editor, player and sandbox also take `--profile`, see [profiling.md](profiling.md) |
| `UnginePlayer [project.ungineproj] [--frames N] [--scene <file>] [--screenshot <png>]` | Runs a project; without an argument the project next to the executable (packaged game, mounts `Content.upak`) |
| `UngineCli <command> ...` | Commands on a project or the running editor, MCP server (`mcp`); see [automation.md](automation.md) |
| `UngineCook <project> <out> [--pak-only \| --patch \| --dlc <name>] [--key <file>]` | Cooks and packages a game (or a patch against the game in `<out>`, or one DLC); exit 0 ok, 1 arguments/project, 2 cooking |
| `Sandbox …` | Developer demo (below) |
| `MakeSounds <dir>` | Regenerates the sample WAVs (`tools/`, not built by default) |

## Packages

`cpack -C Release` in the build directory: Windows NSIS setup (if `makensis` is found) + ZIP, Linux
TGZ. Names: `Ungine-<version>-windows-x64.{exe,zip}`, `Ungine-<version>-linux-x64.tar.gz`;
the release workflow adds `Ungine-<version>-linux-amd64.deb` (`resources/linux/make-deb.sh`). Everything
is installed below `bin/` (the license texts next to it: `LICENSE-MIT`, `LICENSE-APACHE`, `licenses/`):
the executables, on Windows the Microsoft C++ runtime DLLs (also copied into packaged games), `shaders/` (SPIR-V + `source/`), `templates/`, `samples/`
(models, scripts, sounds), `resources/` and on Linux `install-desktop-integration.sh`. Details in
[folders/cmake.md](folders/cmake.md).

## Sandbox

`Sandbox [model.glb] [--frames N] [--editor] [--lights N] [--instances N] [--physics N]
[--cpu-culling] [--debug-view N] [--hot-reload] [--uncompressed] [--script graph.ugraph]`

- Default model `assets/models/WaterBottle.glb`. Exit codes: 0 ok, 1 load error, 2 validation errors.
- Creates a floor (12 × model radius), sets `shadows.maxDistance = 10 r`, `ao.radius = 0.2 r`.
  Small models (radius < 0.5) are scaled to ~1 m for physics.
- `--instances N`: box grid, every tenth bobs (dirty transforms, BVH, shadow invalidation).
  `--hot-reload`: live reload of assets and shaders. `--uncompressed`: RGBA8 instead of BC7/BC5
  (lavapipe decodes BC in software). `--script`: graph on the model root (opened in the editor).
- Keys: RMB + WASD/QE camera, T tonemapper, −/= exposure, arrows sun, B bloom, P shadows, C cascade
  colors, O AO, V debug view, K GPU/CPU culling, F5 reload/retry the model, X auto exposure, L light
  stress demo, G drop 40 bodies, H remove them, left click pushes a body, J character mode (WASD,
  Space jump, Shift run), **F1 editor on/off**. The title shows CPU times and physics stats.

## Tests

| Suite | Contents |
|---|---|
| `EngineTests` (CPU) | `CoreTests`, `ScriptTests`, `BlueprintTests` (incl. prefabs), `Blueprint2Tests`, `Blueprint3Tests`, `ProjectTests`, `AudioTests`, `AudioMixTests`, `LifecycleTests` (randomized lifecycle audits), `StreamingTests`, `CookTests`, `PhysicsToolsTests`, `PlayerTests` (camera navigation, player figure), `ParticleTests`, `NavigationTests`, `AiTests`, `AnimationTests`, `RenderingTests`, `TerrainTests`, `TerrainGeneratorTests`, `MaterialTests`, `MalformedInputTests` (crafted files, allocation limits via `AllocationProbe`) |
| `EngineGpuTests` | Real Vulkan device + window: rendering, culling, shadows, assets, editor workflows, UI automation |
| Smokes (CTest) | `SandboxSmoke`, `SandboxEditorSmoke`, `SandboxLightsSmoke`, `SandboxInstancesSmoke`, `SandboxPhysicsSmoke`, `SandboxPhysicsEditorSmoke`, `SandboxCpuCullingSmoke`, `SandboxHotReloadSmoke`, `UngineEditorSmoke`, `UnginePlayerSmoke`, `UnginePlayerBasicSmoke`, `UnginePlayerLevelSwitchSmoke`, `UnginePackagedPlayerSmoke`, `UnginePatchedPlayerSmoke` with setup fixtures from `tests/MakeProject.cmake` and `tests/PatchSmoke.cmake` |

Running them (Linux, headless):

```
ninja -C build
build/tests/EngineTests [filter]
VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
  xvfb-run -a build/tests/EngineGpuTests [filter]   # texts from case names: Editor_,Render_Material
cd build && xvfb-run -a ctest -E "^Engine(Gpu)?Tests$" -j3   # smokes need a display
```

Test helpers: `UNGINE_TEST_SCREENSHOT=<png>` saves a screenshot from GPU tests that support it;
editor tests use `.layoutFile = {}` so `editor.ini` does not interfere; under Xvfb the cursor lags one
frame (hold end positions for two frames). See [folders/tests.md](folders/tests.md).

## Continuous integration

- **`.github/workflows/ci.yml`** (PRs, pushes to main, manual runs; other branches are tested
  through their PR, so a push no longer runs every job twice): Linux GCC and Clang Debug plus GCC
  Release (optimizer-only warnings, tests that rely on assertions), all with
  `-DENGINE_WARNINGS_AS_ERRORS=ON` + `EngineTests` + the developer tools (`MakeSounds`, not part of
  `all`); the GPU suite (lavapipe, Xvfb, synchronization validation, CTest without `EngineTests`) on
  GCC Debug for PRs, main and manual runs; Windows VS 2022 Debug with `/W4 /WX` + `EngineTests` +
  tools (pinned Vulkan SDK for glslc and the validation layer, cached per version), and for PRs, main
  and manual runs the same GPU suite and smokes on Mesa's lavapipe (`pal1000/mesa-dist-win`) with the
  loader from LunarG's Vulkan runtime installer of the same SDK version. The runner is elevated, so
  the loader ignores `VK_DRIVER_FILES`: driver and layer are registered under
  `HKLM\SOFTWARE\Khronos\Vulkan`. FetchContent sources are cached in `.deps` (build folders removed
  before saving).
- **Pinned downloads** (both workflows): actions by full commit SHA (the tag in a comment); the
  Vulkan SDK, the Vulkan runtime and Mesa by version and SHA-256 in the Windows jobs' `env`, checked
  before anything runs. To update, change version and hash together in `ci.yml` and `release.yml`
  (LunarG's hashes are in the winget-pkgs manifests `KhronosGroup.VulkanSDK` / `KhronosGroup.VulkanRT`;
  Mesa: `sha256sum` of the release asset). Values reach scripts through `env`, never through `${{ }}`
  inside `run`.
- **Publishing waits for the workflow `CI`** of the same commit and stops when it is red or was cancelled.
- **`.github/workflows/release.yml`**, automatic builds: every push to `main` builds and tests both
  platforms and publishes the release `build-<run number>` (version `<CMakeLists>-build.<n>`, notes = title
  of the merged PR). The number is compiled in (`-DENGINE_BUILD_NUMBER`), the self-updater compares it
  with GitHub's "latest" release. Only the highest number is "latest" (re-runs of old runs are not), the
  newest five builds are kept. The Windows job also runs the setup silently twice (install, update) and
  uninstalls it.
- The same workflow, named versions (never "latest", kept): *Run workflow* on `main` with `version`
  (empty: `CMakeLists.txt`), `publish` (default on) and `prerelease` builds and tests both platforms,
  then creates the tag `v<version>` on the tested commit and the GitHub release (packages,
  `SHA256SUMS.txt`, a download table plus generated notes; prerelease when asked or when the version
  contains `-`; published with the runner's `gh` CLI, no third-party action with write access).
  Publishing refuses other branches and versions that are tagged already. A pushed tag `v<version>`
  publishes the same way when it points at a commit on `main`; runs with `publish` off and PRs touching
  packaging files (workflow, the updater, `cmake/Package.cmake`, `CMakeLists.txt`, `apps/CMakeLists.txt`, package
  smoke scripts, packaged content: `resources/`, `templates/`, `assets/`, `engine/shaders/`) keep
  workflow artifacts (14 days). Version: tag > input > `CMakeLists.txt` (+
  `-dev.<run>` when not publishing). Linux: Release build,
  `EngineTests`, `cpack -G TGZ`, unpack, `tests/PackageSmoke.cmake` with `RUN_PLAYER=ON` under Xvfb.
  Windows: VS 2022 Release, glslc from the pinned SDK, NSIS (installed via choco if missing), `EngineTests`,
  `cpack -G "NSIS;ZIP"` (prints the NSIS log on failure), unzip + package smoke without the player (no
  Vulkan driver on the runners).
- Never merge a PR with red or running CI.
