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
   "Timesaver connected". The player and the sandbox need `--profile`.

*Edit > Timesaver monitoring* switches it off and on from the next start on (`timesaver.json` in the user's
configuration folder). Games made with Ungine never connect by themselves.

Without an open Timesaver nothing is recorded: a zone costs one check, each measured thread keeps a buffer of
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
only logs a warning.

## What is measured

| Thread | Zones |
|---|---|
| Main | Fixed update, Asset updates, Update, Wait for GPU, Render, Submit + present; inside them Physics, Physics step (Jolt), Blueprint VM, Audio update, UI update, Render scene, Shadow pass, Main pass, Post pass, UI pass |
| Worker *n* | Job |
| Audio device | Audio block |

Frame marks: one per main loop, and the series "Audio block". Counters: "Frame time ms", "Audio block
frames", "Audio load %" (100 % = mixing a block takes as long as playing it).

The pass zones show the **CPU** time for recording the commands. GPU times are in the editor's
statistics (`GpuScope`).

## Rules for new zones

- `TS_ZONE("Name")` measures to the end of the block; names are string literals. `TS_*` never allocate,
  lock, wait or do I/O, so they are fine on the render, physics and audio threads. About 90 ns per zone:
  measure passes and systems, not single entities.
- A thread records only after `timesaver::register_thread` (setup; allocates). Threads that a library
  starts use `prepare_thread` in setup and a `ThreadScope` in the callback, as in `AudioEngine.cpp`.
- `Application` owns the `ProfilingSession` and starts it before any other thread.
