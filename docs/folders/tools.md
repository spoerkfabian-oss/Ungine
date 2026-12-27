# Folder `tools/`

Developer-only utilities. Nothing here is built by default (`EXCLUDE_FROM_ALL` in
`tools/CMakeLists.txt`) or installed; CI builds every tool explicitly (step "Build tools") so they
keep compiling with the warning flags.

## MakeSounds

Generates the sample sounds in `assets/sounds/` (and the copies in the templates). Everything is
synthesized and deterministic, so the files carry no third-party license (CC0).

```
cmake --build build --target MakeSounds
build/tools/MakeSounds assets/sounds          # Windows: build\tools\<Config>\MakeSounds.exe
```

Output: `impact.wav`, `hum.wav`, `chime.wav`, `music_loop.wav` (16-bit PCM). After regenerating, copy
the changed files into `templates/*/Content/Sounds/` and update `assets/sounds/LICENSE.md` if the
list changes.

## MakeTemplateArt

`python3 tools/MakeTemplateArt.py` (needs Pillow) draws the pictures of the 2D templates and writes the Blueprints and the
scenes of `templates/Side25D`, `Platformer2D` and `Above2D`. Nothing comes from third parties, and every run gives the same files.

## Adding a tool

Add an `EXCLUDE_FROM_ALL` executable to `tools/CMakeLists.txt`, link `Engine`, call
`engine_set_warnings(<target>)` and put it in the `Tools` IDE folder, add its target to the "Build
tools" steps in `.github/workflows/ci.yml`, then document it here.
