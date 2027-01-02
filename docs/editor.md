# Editor, player, cook tool and projects

The engine core does not depend on ImGui; everything editor-related lives in the `Editor` library
(`editor/`) and the apps (`apps/`).

## Projects (`Core/Project.h`, `Core/Platform.h`)

- `.ungineproj` (JSON v1): name, start scene (relative), window size/fullscreen/vsync, audio settings,
  input map, navigation settings, save version, loading screen. `Load` falls back to the file name
  (with a warning) when `name` is not a valid project name, since it becomes a path component of the
  packaged game; it refuses the file when that is not valid either. Packaging: `Assets/Packaging.h`.
- `Project::Create(location, name, template)` copies the template (everything except
  `template.json`), creates `Content/` and `Saved/`. `Load / Save / Relative / StartScene /
  ContentDirectory / SavedDirectory`, `ProjectTemplates()` (each folder in `TemplateDirectory()` with
  a `template.json`), recent list (`recent_projects.json`, max 20, missing files dropped).
- Platform helpers: executable path/directory, `UserConfigDirectory` (`%APPDATA%/Ungine` or XDG),
  `HomeDirectory`, `LaunchProcess` (CreateProcessW / posix_spawn; own children are reaped),
  `OpenInFileBrowser`, `SiblingExecutable`, `ShaderDirectory()` (env `UNGINE_SHADER_DIR` →
  `<exe>/shaders` → build tree), `TemplateDirectory()` (`<exe>/templates` → source tree),
  `CommandLineUtf8` (Windows: `CommandLineToArgvW`), UTF-8 path helpers, `Log::OpenFile`.
- `Window`: fullscreen/maximized in `WindowDesc`, `SetFullscreen`, `SetSize`, `SetIcons`, procedural
  `EngineIcon`, `CancelClose`.

## UngineEditor (`apps/editor`)

- Without an argument the **project browser** (`ProjectLauncher`, its own `Application`) opens: recent
  projects with a context menu, new project from a template (name + location via a folder dialog),
  Open…. Then the **editor** runs as a second `Application` in the same process with the project:
  working directory = project root, caches and layout under `Saved/`, start scene opened, title
  "Project – Scene* – Ungine Editor". Closing with unsaved changes asks (`Editor::ConfirmQuit` + modal
  Save all / Discard / Cancel).
- On Windows the GUI apps link with `/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup` (no console) and embed
  the icon (`resources/windows/ungine.rc`; the editor also its name and version, `editor.rc.in`).
- An error that ends the program (no Vulkan 1.3 driver, a broken project) shows a message box
  (`ShowErrorMessage`; Linux: zenity or kdialog when installed), not in `--frames` runs.

### Self-update (`Core/SelfUpdate.h`, `Editor/UpdateWindow.h`)

- `SelfUpdater` is owned by `main()` and passed to the project browser and the editor
  (`EditorContext::updater`, null in tests). States: Checking → Available → Downloading → Ready; the work
  runs on its thread, `Poll` takes results once per frame. Copies without a build number never go online.
- Check: GitHub's latest release (`build-<n>`) against `EngineBuildNumber()`. `DetectInstall` picks the
  package: Windows setup (`Uninstall.exe` present), Windows ZIP, Linux `.deb` (marker file
  `package` next to `bin/`), Linux `.tar.gz` in a writable folder.
  Only assets below the repository's download address with a SHA-256 digest are taken.
- Download with the system's `curl` (https only, cancellable), SHA-256 check, unpacking with the system's
  `tar` into `<user settings>/update/build-<n>`. Paths go to these tools relative to their working folder:
  the Windows ones read arguments in the ANSI code page.
- *Restart and update* closes the window through the normal quit dialog; then `LaunchInstall` starts a
  script (PowerShell / sh) that waits for the process, runs the setup silently and elevated (`/S /D=`), has
  `pkexec apt-get install` replace the `.deb`, or copies the files, and starts the editor with the same project. A failure is written to
  `update/failed.txt` and shown at the next start.
- `update/settings.json`: `checkAtStart`.

## Editor layout and panels

- **Look** (`Ui::ApplyTheme`, `Editor/UiTheme.h`): Roboto Regular 16 px (bold for section headers), Material
  Icons merged into both fonts, neutral dark grays with one blue accent. The fonts are subsets in
  `resources/fonts/`, embedded into the binary by `cmake/EmbedFiles.cmake`. Style colors are linearized for
  the sRGB swapchain; draw-list colors of panels go through `Ui::Rgb` (a plain `IM_COL32` comes out brighter;
  viewport overlays use it on purpose). Use `Ui::Header` for sections and `Ui::IconButton` for icon buttons.
- **UI scale** (`Ui::SetScale`, `Ui::Px`): the display scaling of the monitor the window is on (100–400 %),
  checked every frame; `UNGINE_UI_SCALE=1.5` overrides it. ImGui scales text and style; every other fixed
  length must go through `Ui::Px`, first window sizes through `Ui::WindowSize`. `PushFont` takes unscaled
  sizes. The zoom of the Blueprint and material canvases is in screen pixels, so it includes the scale.
- **Toolbar** under the menu bar: save, undo, play controls in the middle, scene name (`*` = unsaved changes; a click opens *Changes*).
  **Status bar** at the bottom: last message, frame rate.
- `ImGuiLayer` (private): ImGui 1.92.9 docking, GLFW backend chained with the engine callbacks, Vulkan
  backend with dynamic rendering and its own descriptor pool,
  no keyboard navigation (keys stay engine hotkeys). Viewport textures are freed after
  `kFramesInFlight + 1` rendered frames (own list; they must not outlive the backend).
- `Editor` (`EditorContext`: window, renderer, scene, assets, scene renderer, camera + optional
  physics, scripts, audio, particles, navigation, animation, AI, streaming, project, layout file,
  model references): dock space with a default layout (DockBuilder).
- **Viewport:** scene rendered into a texture sized to the panel, only when visible; left bar with
  gizmo modes (keys 1/2/3, local/world; all keys here: the Ungine set), Anchor (joint frame), Link start / Link end (the gizmo moves a selected Nav Link's
  point, one undo step per drag). Turning uses own rings (`RotateGizmo`): the nearest one within 18 px (times the
  interface scale) is taken and shown in yellow, also one seen from its edge; a drag follows the pointer around the center, or along a
  ring seen from its edge. Moving and scaling: ImGuizmo. Right bar with Game (view through the primary camera, gizmo off) and the
  Show menu (Lights, Audio, Effects, Volumes, Colliders, Bones, Navigation, AI, BVH).
  **Looks** (light bulb): finished picture, without light, only light, surface directions ([rendering.md](rendering.md#debug-views-and-stats);
  the same `post.debugView` as in the Renderer panel, undoable, not saved). **Fast preview** (lightning): `SceneRenderer::fastPreview`, quality Low
  without exceptions at half the resolution; kept in the layout file like the other performance choices of this editor.
  **Bones** draws the skin joints of the selected model instances (or of the instance a selected node
  belongs to); a click on a joint selects its node entity. While playing, the Animation Controller
  inspector lists the graph's IK goals: **Drag** puts the gizmo on the goal's end bone and moves its
  target (`AnimationSystem::SetIkTarget`, runtime only, no undo), **Release** clears it; Stop forgets it.
  ImGuizmo results become local TRS relative to the parent's world matrix. Picking by GPU ID buffer
  (two frames late), Ctrl/Shift-click toggles, box selection by dragging (bounds centers), F frames the
  selection's world bounds, Delete deletes. Hotkeys only when the viewport is hovered/focused.
- **Moving around** (`ViewportNavigation.cpp`, `FlyCamera::Navigate`): after a click into the viewport

  | Input | Editor camera |
  |---|---|
  | W A S D, Q / E | move, down / up; Shift four times faster |
  | Arrow keys, or right mouse button | look around (arrow keys: no button to hold on a touchpad) |
  | Mouse wheel | forward / back; with the right button held: speed |
  | Middle button | pan |
  | Alt + left button | orbit around the selection, else around the surface in the middle of the view |

  The view button (*3D*, *2D side*, *2D above*, *Isometric*) switches to a view without perspective: right mouse button,
  middle button, W A S D and arrow keys move, the wheel zooms ([2d.md](2d.md)).

  **Keys** (Edit → Keys…, `Editor/Keys.h`): one table of commands (`Keys::Command`) with an area (everywhere, scene, viewport tools,
  camera, Blueprint window), two keys each and three sets to start from (Ungine, Unreal, Unity: W E R for the tools, the camera
  only with the right mouse button). Code asks `Keys::Pressed` / `Keys::Held`, menus and tooltips `Keys::Label` / `Keys::WithKey`;
  never a fixed `ImGuiKey` for a command. The window has a search, shows conflicts (same key where both can be meant) and saves the
  set plus the user's changes in `keys.json` of the user's config folder, for all projects; what cannot be read of a damaged file
  is as in the set.

  Keys with Ctrl are shortcuts, never movement (also when Ctrl is released first); text fields keep their
  keys. A hint at the bottom of the viewport lists the keys; it hides itself after 20 s of moving
  (Show → Controls brings it back; saved in the layout file, section `[Viewport][Controls]`).
- **Inspector:** every component is a `Ui::Section`. Rarely used and technical values (entity, UUID, damping, solver and state rows)
  are below its `Ui::MoreRow`, closed at first. What the user folds is remembered per kind of component, not per entity (layout file,
  `[Inspector][Sections]`); a right click on a heading folds or unfolds all.
- **Playing as a figure:** Play gives keys and mouse to the scene's *Player Controller*
  ([scene.md](scene.md#player-controller)). Without one, a temporary first-person figure starts on the
  ground below the camera, after Open Level below the level's saved camera (`Editor::SetPlayFigure`; Show →
  Play as a figure). Not in scenes that move themselves: scripts plus a character that no Nav Agent drives, or
  a camera carried by a scripted entity; it also leaves when a script switches the camera. Nothing solid
  below: the hint says so, and the search goes on for 10 s (streamed levels bring their ground later). Esc frees the mouse, a click into the viewport
  takes it again, Ctrl+P stops. Pause and breakpoints free the editor camera; Stop puts it back where it was.
  **Play from here** (crosshair beside Play, Ctrl+Shift+P, `Editor::Play(PlayStart::Camera)`, `play` with `fromCamera`): the scene's own
  figure is put on the ground below the camera after the snapshot and looks the same way, so Stop puts it back. Without solid ground
  there it starts at its usual place (in a scene with streaming volumes it first waits up to 10 s at the camera for the levels around it); a side view keeps its plane. A scene without a figure gets the temporary one, also with
  *Play as a figure* off.
  Add → **Player Character** creates a third-person one. New primitives (Add → Plane, Cube, …) get a
  static body with a fitting collider, so figures and bodies stand on them.
- **Automatic backup** (`Backup.cpp`, `Core/WorkBackup.h`): while something is unsaved (scene, Blueprints, terrain, open asset
  windows, project settings), copies go to `Saved/Backup` every 5 minutes (File → *Automatic backup*: 1 to 30 minutes, off,
  *Back up now*; kept in the layout file) and before every Play. The project's own files are never touched by it. It waits while
  something is dragged or typed. Saving everything or closing the editor removes the copies. After a crash or a power cut the next
  start lists them: *Restore* puts them into the project (the files they replace stay in `Saved/Backup/Replaced`, the newest five times),
  *Throw away* deletes them. Files saved again after their copy was made are not offered; saving or giving up one of several
  things rewrites the backup at once. Two editors with the same project do not disturb each other. New savers need nothing special when they
  write with `WriteFileAtomic`: `CapturedFileWrites` collects what they would store; add the call in `Editor::BackUpNow`.
- **Appearance** (Edit → *Appearance...*, `Appearance.cpp`, `Editor/Look.h`): theme (dark, light, high contrast), one accent
  color for buttons and selection, text size (12 to 32; buttons and windows grow with it). `Ui::Look` is one per process, used by
  the project browser too, and kept per user in `look.json` in the configuration folder. Text on the accent color stays readable:
  the ground is moved away from the text until the contrast fits. Rules for new windows: colored text through `Ui::Readable`
  (write the color for the dark theme), grounds of lists and cards through `Ui::Surface`, areas that stay dark in every theme
  (graphs, bars over the scene) inside a `Ui::DarkArea`.
- **Title bar** (`Editor/WindowBar.h`, `Engine::Window`, `WindowFrame.cpp`): the menu row is the window's title bar, with the three
  buttons of the owner's other programs (minimize, maximize, close). Empty parts of the row move the window, a double-click
  changes between full and normal size, the window's edges change its size; all of it works while a dialog is open, too. `Window::SetOwnFrame`
  removes the system's bar, `BeginDrag` hands moving and resizing to the system (X11: `_NET_WM_MOVERESIZE`; Windows:
  `WM_NCLBUTTONDOWN` on a window whose whole area is content). The system keeps the release of the mouse button for itself, so `BeginDrag`
  sends one. *Edit > Appearance > Title bar* brings the system's back; where the window manager cannot move windows on request
  (also native Wayland, macOS) it stays anyway. Games keep the system's title bar.
- **Window layouts** (View → *Window layout*): *Standard*, *2D*, *Blueprint*, *Landscape* (`Editor::SetLayout`), and own ones under a
  name (`SaveLayout` / `LoadLayout` / `DeleteLayout`), kept per user in `layouts.json` for all projects. Only which windows are
  shown and the `[Window]` / `[Docking]` sections are stored: other choices of the project's layout file are not touched.
- **Windows by name:** `UngineEditor <project> --window terrain` opens with that window in front (`Editor::ShowWindow`: terrain, content,
  blueprint, navigation, levels, renderer, hierarchy, inspector, stats, load, assets, project-settings, appearance, keys; others are ignored with a warning).
- **Hierarchy:** tree, selection, drag & drop reparenting (world pose kept), context menu (create
  child, focus, delete, lights, prefab operations), "Add" menu (entities, lights, audio, particles,
  volumes, decals, fog, navigation, terrain). Changes are applied after drawing. Colors: prefab
  instances blue, streamed entities turquoise, constructed entities grey.
- **Inspector:** name, TRS with an Euler cache (no flips), a section per component, "Add component",
  multi-selection edits (`ApplyEntityStateDiff`, one undo step; shows the primary's values), prefab
  header (file, levels, overrides with per-key revert, Apply/Apply to…/Revert all/Unlink/Create
  variant), instance variables, tags.
- **Renderer panel:** lighting/sun, post, shadows, local shadows, AO, lights, culling, TAA, SSR, decals,
  fog, physics, audio, camera. **Stats:** CPU frame graph, GPU timings, draw/cull stats, VMA budgets,
  validation errors, physics/audio/particles/navigation/animation sections. **Load:** see [below](#load). **Assets:** hot-reload
  switches, shader status, upload queue, tabs Models/Textures/Sounds with previews, memory, reload/
  retry/release.
- **Content browser** (with a project): folders and typed files (Scene, BP, Model, Tex, SND, CUE, PFB,
  PFX, PHYS, ANIM, TER, MAT, MINST, TYPE); double-click opens or places, drag & drop into the viewport
  (models, pictures as sprites, prefabs, sounds/cues, effects, terrains, materials onto meshes) or onto the selection
  (Blueprints); "Add" (folder, Blueprint, scene, library, enum, struct, interface, physics material,
  sound cue, particle effect, animation graph, terrain, material, material instance); import, move,
  rename (with reference repair), delete (confirmation; with a project the file or folder, a scene
  with its baked navmesh, moves to `Saved/Trash/<time>-<n>/` and Ctrl+Z restores it and the start
  scene; restores never overwrite a name taken again; trash folders older than 7 days are purged when
  the editor opens the project; without a project the delete is permanent); set as start scene; assign to
  selection; create child blueprint/variant/instance. Rename (`RenameContent`) takes plain names that
  every platform can store (`ContentNameProblem`: no separators, `<>"|?*`, control characters,
  trailing dot or space, or Windows device names such as `CON`, `nul.txt`, `COM1`, `LPT9`). Rename and
  move share `RelocateContentAsset`, an editor command (Ctrl+Z / Ctrl+Y move the files and the
  repaired references back and forth). Stored paths are found through `AssetPaths` (one list for
  serializer, cooker and repair; Blueprint pins holding asset paths are listed in `AssetPathPins`);
  folder moves also fix relative paths from inside the folder to files outside it. Open Blueprint,
  Particle, Animation Graph and Material documents follow a move with their unsaved edits and history
  (every held state is rewritten through `DocumentRewrite` / `RewriteDocumentState`; a document whose
  folder moved is read again from the new folder even when no stored value changes); one with
  unsaved changes blocks a delete, also when the delete is redone after reopening it. The same holds for
  the sound cue, physics material and Blueprint type windows and for terrains of the open scene
  (`TerrainStore::Relocate` takes loaded terrains to their new path, unsaved edits included). Placed models
  follow a move with a new handle; the old one keeps one keep-alive entry in `modelRefs` for scene
  undo (`m_RelocationKeepAlive`, at most one per model however often the move is undone / redone). Moves never replace an existing item; across volumes they copy, and a removal that fails
  half way is restored from the copy (`MoveContentPath`).
- Sound cue, physics material and Blueprint type windows (`AssetDocument`): each has its own undo
  history (deleting a variant, value or field included), Undo / Redo buttons and an undoable Revert;
  one with unsaved changes keeps them when another file is opened; *Save all* and quitting include them.
- Shortcuts: while any of these document windows (Blueprint, Particle, Animation Graph, Behavior, Material too) has the focus, Ctrl+Z /
  Ctrl+Y / Ctrl+S belong to that document only (Ctrl+P still plays).
- Other windows: Blueprint, Blueprint types, Find in Blueprints, Particle Effect, Animation Graph, Behavior ([ai.md](ai.md)),
  Material, Sound Cue, Physics material, Terrain, Navigation, Levels, Project Settings (incl. input,
  navigation, loading screen, save version), Package report, file dialog (filters, places, overwrite
  prompt, folder mode).

## Undo/redo (`History`)

- Max 256 steps; commands reference entities by UUID. Component edits are before/after state
  snapshots; the inspector detects changes by comparing snapshots per frame (an active widget is one
  session until released). One gizmo drag = one step (multi-selection moves by the same world delta
  around the primary's pivot). Create, delete (subtrees with parent and sibling index), duplicate
  (Ctrl+D), reparent (world pose kept), prefab operations (subtree snapshots; *Apply to prefab* and
  *Create prefab* over an existing file also restore the prefab file, unless it was changed elsewhere meanwhile).
- A step that cannot be undone or redone (a file in use, unsaved edits in the way) changes nothing, keeps its place in the
  history and says why in the status line (`History::Run`; lambdas may return `bool`).
- **Settings undo** (`TrackSettings`, every frame after the panels): baselines for renderer settings
  (scene-file JSON without debug flags), physics settings, project settings and the view state
  (overlays, Game cam, debug view). A difference with no active widget becomes one step ("Renderer
  settings", "Physics settings", "Project settings", "Viewport view"). Camera: only jumps (Focus) and
  camera fields in the renderer panel; flying is not undoable. `EditCommand::sceneChange` is false for
  project/view/camera steps, so `History::Dirty` (the "*" marker) counts scene changes only.
- Asset windows (Blueprint, Material, Particle, Animation, Sound Cue, Physics material) keep their own
  undo.

## Scenes in the editor

File menu New/Open/Save/Save As (Ctrl+N/O/S/Shift+S), unsaved-changes prompt, Open checks the file in
a scratch scene first, messages in the status bar. Save all saves scene, project, open asset windows
and terrains. `EditorContext::modelRefs` owns all models the editor acquired (released on New/Open).

**Changes** (View → Changes since saving, or a click on the scene name; `Changes.cpp`): `CompareScenes` (`Scene/SceneChanges.h`)
compares the scene with its text when it was opened or last saved and lists new, removed and changed entities and scene settings in
words; a click selects. The text is taken after loading, not from the file, so fields that an older file lacks are no change. Worked
out again after every undo step while the window is open. Terrain files and the editor camera are not compared.

## Play mode

- Play/Pause/Step/Stop (Ctrl+P): Play commits pending edits, snapshots all roots and resets physics;
  Stop clears the scene, restores the snapshot (selection by UUID) and resets all systems. While
  playing: no history, undo/redo off, saving blocked, New/Open stop first; viewport border green
  (playing), orange (paused), red (breakpoint).
- Systems in Play: physics `FixedUpdate` + interpolation, `ScriptSystem` (begin after physics sync,
  input only with viewport focus), audio, particles, navigation, animation, level streaming around the
  editor camera, decals ageing, runtime UI input. Open Level in Play is synchronous and lasts until
  Stop.
- The editor's own public API (used by tests): selection, duplicate/delete, undo/redo, scene files,
  Play/Stop, `SimulateMouse/Key/Text`, package report, and per-system helpers (e.g. `AssignMaterial`,
  `CreateTerrain`, `BakeNavigation`, `CreateChildBlueprint`, `CreatePrefabVariantOf`,
  `ExpandAudioMixer`, `ExpandRenderingSections`, `UndoLabel`).

## Learning book

*Help > Learning book*: a tutorial whose buttons point at things in the editor or do a step. See
[learning-book.md](learning-book.md).

## Build menu

- **Build & Run** (Ctrl+B): Save all, set a start scene if none, launch `UnginePlayer <project>`
  (it must sit next to the editor).
- **Package project…**: folder dialog → packaging on a worker thread (`StartPackaging`): a
  **Packaging** window shows the progress bar, the current step and **Cancel** (no pak is left
  behind; copied player/shaders stay) → **Package report** window (result, counts, errors, warnings,
  pak entries, Show folder). The editor saves everything first; edits made while packaging are not
  part of the build. `Editor::PackageProject` blocks until done (tools, tests). **Package patch…**
  picks a folder with a packaged game and writes `Patch_<n>.upak` the same way (`StartPackaging(dir,
  true)`). Project Settings → **Pak signing** creates the project's signing key and shows where the
  private key lives (warns when it is missing on this machine).

## Windows outside the editor

Every window can be dragged out by its tab and back in again (Dear ImGui viewports, `ImGuiLayer`); *View > Windows can leave
Ungine* switches it off. Places are kept in the layout file.

- **Drawing:** the other windows are drawn by ImGui's Vulkan backend with swapchains of its own. They show pictures of the frame
  (viewport, previews), so they are submitted in `Renderer::SubmitWithFrame`: after the frame's commands and before its
  fence, which therefore covers them, too (`DeferRelease`, `RemoveTexture` stay valid).
- **Input:** `Window::AttachWindow` chains the callbacks: keys, buttons and mouse of such a window are published as the main
  window's, in its coordinates, so camera, figure and `ViewportRect` work unchanged. The cursor is captured by the window
  the user last clicked. Minimizing the main window minimizes all.
- **Window manager:** it may place a window elsewhere than asked; `FollowSystemWindows` tells ImGui where it really is.
- Off without a layout file, which would keep their places (tests; `SetWindowsLeave` switches it on). `SimulateMouse`
  takes places on the screen and names the window there, because the real pointer may rest elsewhere.
- `cmake/Dependencies.cmake` patches ImGui's Vulkan backend: it changed the layout of swapchain images before acquiring them.
- First places of new windows: `Ui::PlaceWindow` keeps them inside the main window (what sticks out becomes a window of its own).

## Load

*View > Load* (`LoadWindow`) shows what Ungine itself spends its time on, measured by `LoadMonitor` (`Engine/Core/LoadMonitor.h`) in
every build: a curve of processor (main thread without waiting), graphics card and whole frame, every step of every thread, every pass on
the graphics card, CPU share, memory. A click on the curve shows that frame with its course in time.

- **Stutters:** a frame that takes 1.5 times and 4 ms longer than the median of the 60 before it is kept (50 at most) with the step or pass
  that grew most.
- **Pause**, last 2 to 20 s, **Save as table** (CSV in the project's `Saved/Load`, one line per frame), **Own window** (on another monitor if
  there is one).
- It measures while the window is open, also behind another tab. Costs: [profiling.md](profiling.md#the-load-window).

## UnginePlayer (`apps/player`)

- Argument = project file, or the `*.ungineproj` next to the executable (packaged game; mounts
  `Content.upak` next to it). Loads the start scene with renderer and physics settings; runs physics
  (fixed step + interpolation), scripts, audio, particles, AI, navigation, animation, decals, runtime UI
  and level streaming; renders through the primary camera. Esc opens the pause menu, F11 toggles
  fullscreen, F3 shows the load (`AddLoadDisplay`; project setting `loadDisplay`). Caches in `Saved/` (development) or `UserConfigDirectory()/Games/<Name>`; log file
  `player.log`; prints audio/particle/navigation/animation stats on exit.
- Open Level loads asynchronously behind a loading screen (see [scene.md](scene.md#level-streaming)).
- The editor's own performance settings (Renderer > *Performance*: quality, single topics, dynamic resolution) apply to
  its viewport only and are kept in the layout file (`[Performance]` in `Saved/EditorLayout.ini`). Dynamic resolution
  (`KeepFps`) is on from the start for integrated GPUs: with vsync a frame that is a little late halves the frame rate.
- **Options** (`Core/GameOptions.h`, `apps/player/OptionsMenu.h`): `UserSettings` (fullscreen,
  vsync, window size, quality 0–2, a level per graphics topic (`details`), dynamic resolution FPS, shadow quality 0–3, AO, bloom, bus volumes/mute, remapped actions/axes) with
  project defaults, saved as `Settings.json` (`{version, graphics, audio, input}`) per user.
  `Input()` = project map + overrides; `RemapAction / RemapAxis`, `Conflicts`, `ResetInput /
  ResetToDefaults`. `ApplyOptions`: fullscreen, `Window::SetSize`, `Renderer::SetVSync`, caps shadow/
  AO/bloom settings of the level (quality 0 = no sun and local shadows), bus volumes, input map. The
  pause menu has Graphics/Audio/Controls tabs (key and gamepad capture, conflict hint, paging, resets). Actions and axes take the
  names of `BindableKeyNames()`: keyboard, `MouseLeft`…, `GamepadA`…, triggers and stick directions (axes: as far as pushed).
  `Input()` also has the eight actions of the ready-made figure (`FigureActions()`: *Figure Forward*, … *Figure Crouch*, *Figure Attack*); the menu
  shows them when the level has a Player Controller, a project that lists them (Project Settings → Input → *+ Figure keys*) sets
  its own defaults. Editor
  Play applies only the input part. Blueprint nodes in categories Options and Input.

- `--scene <file>` starts with another scene, `--screenshot <file.png>` (with `--frames N`) saves the last frame.

## Monitoring with Timesaver

*Edit > Timesaver monitoring* (on at first, in the downloads): the editor connects to Timesaver whenever that is open
on this computer, for example to find a stutter. See [profiling.md](profiling.md).

## Remote control and command line

*Edit > Remote control* lets `ungine-cli` and AI assistants work in the open editor (off at first); every change
to the scene is an undo step. See [automation.md](automation.md).

## UngineCook (`apps/cook`)

**Package DLC** lists the folders below `Content/DLC/` and writes `DLC_<name>.upak` into a chosen folder.

Console tool: `UngineCook <project> <out> [--pak-only | --patch | --dlc <name>] [--key <file>]` (`PackageProject`,
`CookPak` for `--pak-only` with the same output-folder and start-scene checks, `PackagePatch`; see
[assets.md](assets.md#packaging)).

## Sandbox (`apps/sandbox`)

Developer demo for rendering, physics, audio and scripts; F1 toggles the editor. Command line and
hotkeys: [build-and-test.md](build-and-test.md#sandbox).
