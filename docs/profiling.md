# Profiling with Timesaver

[Timesaver](https://github.com/spoerkfabian-oss/Timesaver) shows what every thread does over time.
Ungine contains its C++ client (`engine/third_party/timesaver/trace_client.hpp`, an unchanged copy).
Everything goes through `Engine/Core/Profiling.h`.

## Use

1. Install a release (they are built with profiling since phase 45b), or build it yourself:
   `cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DENGINE_TIMESAVER=ON -DGLFW_BUILD_WAYLAND=OFF && ninja -C build`
   (Release: a Debug build measures mostly its own checks).
2. Start Timesaver and click **Live**, or run `trace-app live` for a text summary per second.
3. Start the editor. It is always ready for Timesaver (owner decision 2026-12-24) and tries to connect once a
   second, to `127.0.0.1` only, so the order of steps 2 and 3 does not matter. The status bar then says
   "Timesaver records". The player and the sandbox need `--profile`.

*Edit > Timesaver monitoring* switches all of it off and on from the next start on (`timesaver.json` in the user's
configuration folder). Games made with Ungine never connect by themselves.

**After a crash** (owner decision 2027-01-01): while the monitoring is on, the editor keeps its last 30 to 60 seconds on
disk, also without an open Timesaver (Linux `~/.local/state/timesaver/recordings`, Windows
`%LOCALAPPDATA%\TimesaverRecordings`). A normal end deletes them. After a crash, or an error that ends the editor, they stay and
Timesaver lists them under *Recordings*; the step that was running is the last one shown. At most 20 are kept. Ungine itself
sends nothing anywhere. Games, `--profile` in the player and recordings into a file have no crash memory
(`ProfileOptions::crashMemory`). With it the editor records all the time (about 90 ns per zone). If Timesaver is installed but not running,
the client starts its measuring in the background (Timesaver's own settings can forbid that).

Without crash memory nothing is recorded while no Timesaver is open: a zone costs one check. Each measured thread keeps a buffer of
2 MiB, and a background thread wakes up once a second. Timesaver lists the programs by name and build
(`ProfileOptions::program`): the editor as "Ungine", a game under its project's name.

| Option | Meaning |
|---|---|
| `--profile` | Stream live to Timesaver (the editor: also when it is switched off) |
| `--profile=FILE.trace` | Record into a file instead (wins over `--profile`) |
| `--profile-port N` | Another port than 47800 |

The installed program: `ungine --profile` (Linux `.deb`), `"C:\Program Files\Ungine\bin\UngineEditor.exe" --profile`
(Windows).

Without `ENGINE_TIMESAVER` (the default when building yourself) the macros compile to nothing and `--profile`
only logs a warning; the Load window works all the same.

## What is measured

| Thread | Zones |
|---|---|
| Main | Window events, Fixed update, Asset updates, Update, Wait for GPU, Render, Submit + present (Present, Other windows); inside them Physics, Physics step (Jolt), Blueprint VM, Audio update, UI update, Render scene, Shadow pass, Main pass, Post pass, UI pass |
| Worker *n* | Job |
| Audio device | Audio block |
| Package, Cook *n* | Package game / patch / DLC, Cook content, Prepare texture |
| Import | Import files |
| Updates | Check for updates (*Help* menu; the check at the start runs before the recording), Download update |

Long steps, on the thread that does them: Start Vulkan, Start renderer, Start scene renderer, Initialize, Create pipeline, Compile shader,
Open scene, Read scene, Build scene, Save scene, Save all, Back up, Start playing, Stop playing, Build & Run, Import model, Optimize model,
Read cooked model, Prepare texture, Build navigation, Generate terrain.

Frame marks: one per main loop, and the series "Audio block". Counters: "Frame time ms", "Audio block
frames", "Audio load %" (100 % = mixing a block takes as long as playing it).

The pass zones show the **CPU** time for recording the commands. GPU times are in the editor's
Load and Stats windows (`GpuScope`).

## The Load window

The same zones feed the editor's Load window and the F3 display in games ([editor.md](editor.md#load)) without Timesaver and in every build
(`LoadMonitor`, `LoadRecording`). Each thread writes begin and end into a ring of 8192 events; the main thread reads all rings at
the end of a frame. Full ring: steps are left out, never mixed up. While nobody looks a zone costs one check, while recording
about 60 ns in a release build. GPU times arrive some frames later and are put to their frame by `GpuProfiler::FrameSerial`.

## Rules for new zones

- `PROFILE_ZONE("Name")` measures to the end of the block, `PROFILE_WAIT("Name")` marks waiting (GPU, screen), which does not count as
  work; names are string literals. They never allocate,
  lock, wait or do I/O, so they are fine on the render, physics and audio threads. About 90 ns per zone with Timesaver:
  measure passes and systems, not single entities. `TS_FRAME` and `TS_COUNTER` reach only Timesaver.
- New steps that can take longer than a frame (or can crash) get a zone, too. Fixed names only, never file names, paths or
  other texts of the user: recordings can be passed on.
- A thread records only after `NameProfiledThread` (setup; allocates). Threads that a library
  starts use `prepare_thread` / `PrepareThread` in setup and both `ThreadScope`s in the callback, as in `AudioEngine.cpp`.
- `Application` owns the `ProfilingSession` and starts it before any other thread; the session registers the thread that
  makes it as "Main".
