# Profiling with Timesaver

[Timesaver](https://github.com/spoerkfabian-oss/Timesaver) shows what every thread does over time.
Ungine contains its C++ client (`engine/third_party/timesaver/trace_client.hpp`, an unchanged copy).
Everything goes through `Engine/Core/Profiling.h`.

## Use

1. Install a release (they are built with profiling since phase 45b), or build it yourself:
   `cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DENGINE_TIMESAVER=ON -DGLFW_BUILD_WAYLAND=OFF && ninja -C build`
   (Release: a Debug build measures mostly its own checks).
2. Start Timesaver and click **Live**, or run `trace-app live` for a text summary per second.
3. Start the editor, player or sandbox with `--profile`. The order of steps 2 and 3 does not matter:
   the program tries to connect once a second, to `127.0.0.1` only.

| Option | Meaning |
|---|---|
| `--profile` | Stream live to Timesaver |
| `--profile=FILE.trace` | Record into a file instead (wins over `--profile`) |
| `--profile-port N` | Another port than 47800 |

The installed program: `ungine --profile` (Linux `.deb`), `"C:\Program Files\Ungine\bin\UngineEditor.exe" --profile`
(Windows). Without `--profile` nothing is recorded or opened; a zone then costs one check.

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
