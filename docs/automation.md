# Command line, remote control and MCP server (`automation/`, `apps/cli`)

Everything a program can do with Ungine from outside is one table of commands (`Automation::Commands()`).
It is offered three ways:

- **`UngineCli`** (installed as `ungine-cli` by the `.deb`): commands in a terminal, answers as JSON.
- **MCP server** (`ungine-cli mcp`): the same commands as tools for AI assistants such as Claude Code.
- **Remote control of the running editor**: the first two talk to it when it has the project open.

## Set up for Claude Code

1. Once in a terminal: `ungine-cli setup-claude`, or by hand
   `claude mcp add --scope user ungine -- ungine-cli mcp`. With the Windows setup or an archive use the full path
   of `UngineCli`; the editor shows the finished command under *Edit > Remote control*.
2. In the editor: switch on *Edit > Remote control > Let programs on this computer control the editor*.
   The choice is kept. Without it, commands can read the project but not change what the editor has open.
3. Start a new Claude Code session; `/mcp` lists the server `ungine`.

Any other MCP client starts `ungine-cli` with the argument `mcp` (`--project <folder or file>` fixes the project).

## Where a command works

`Router` decides per command:

| Situation | What happens |
|---|---|
| An editor has the project open, remote control on | The command runs in the editor, visible at once. Each change to the scene is one undo step; files that are written (`asset_write`, `blueprint_edit`, a prefab, a saved scene) are not undone |
| An editor has it open, remote control off | Reading works on the saved files; changes are refused with the hint where the switch is |
| No editor | The command works on the project files (`FileHost`: no window, no GPU). Every change is saved at once, there is no undo |

The project is the one named with `project`, else the one of the current folder (or a folder above it), else the
one that is open in an editor. `status` tells which one is used and what is open.

## Commands

`ungine-cli help` lists them, `ungine-cli help <command>` shows the arguments. *(editor)*: only there.

| Area | Commands |
|---|---|
| Projects | `status`, `project_list`, `project_create`, `project_use`, `project_info`, `project_set`, `editor_open` |
| Scenes | `scene_info`, `scene_open`, `scene_new`, `scene_save`, `scene_set` (renderer settings: editor) |
| Entities | `component_list`, `entity_list`, `entity_get`, `entity_create`, `entity_set`, `entity_delete`, `entity_duplicate`, `entity_parent` |
| Tile maps | `tilemap_edit` (rectangles, rows of tile numbers, clear, solid tiles) |
| Prefabs | `prefab_create`, `prefab_place`, `prefab_edit` (apply, revert, unlink) |
| Assets | `asset_list`, `asset_read`, `asset_check`, `asset_write`, `asset_example`, `asset_import`, `asset_open` *(editor)*, `asset_move` *(editor)*, `asset_delete` *(editor)* |
| Blueprints, materials, behaviors | `node_list` (also the boxes of behavior trees: `graph` = `behavior`), `blueprint_edit` |
| Game | `test_game` (own process: messages, errors, picture of the last frame), `package`, `run_game` *(editor)* |
| Editor | `play`, `pause`, `stop`, `screenshot`, `camera`, `select`, `undo`, `redo`, `log`, `navigation_bake` *(all editor)* |

```bash
ungine-cli project-create --folder ~/games --name Demo --template Physics
cd ~/games/Demo
ungine-cli entity-create --name Lamp --kind point_light --position 0,3,0
ungine-cli entity-set Lamp --components '{"light":{"intensity":40}}'
ungine-cli entity-list --component light
ungine-cli test-game --frames 200
```

Names may be written with `-` or `_`. Arguments are `--name value` (lists with commas, or JSON), the first required
one needs no name, `--json '{...}'` (or `--json -` for stdin) takes all at once. Answers go to stdout as JSON,
messages to stderr. Exit code: 0 done, 1 refused or failed, 2 wrong usage.

2D: `entity-create --kind sprite --components '{"sprite":{"image":"Content/Textures/a.png"}}'`, `--kind player` with
`player.view` = `side`, `above` or `isometric` ([2d.md](2d.md)). Levels: `--kind tile_map` with `tileMap.image`, `columns`, `rows`,
then `tilemap-edit Level --rects '[{"x":-10,"y":-3,"width":20,"height":3,"tile":1}]' --solid 1` (y points up, tiles are numbered
from 1).

Conventions in arguments and answers:

- Entities are named by id, by name if it is unique, or by a path of names (`Room/Table`). **Ids are text**: they
  are 64-bit numbers, which JavaScript clients would round.
- Rotations are degrees around x, y, z (`rotationDegrees`), positions meters with y up.
- Files are relative to the project folder; commands write only inside it, assets only below `Content/`.
- A component patch follows RFC 7396: fields left out stay, `null` removes a component. Unknown fields and values
  the engine would not take are refused with the reason, and nothing changes.
- After a change the answer holds only the components it was about; `entity_get` shows all.

`ungine-cli book <folder>` writes the [learning book](learning-book.md) as web pages (`index.html` picks the language).

## How it is built

- `automation/include/Automation/Commands.h`: the table (name, summary, JSON schema of the arguments, function),
  `CheckArguments`, `Run` and the interface `Host`. A command is written once against `Host`; `RemoteControl`
  (`editor/src/RemoteControl.h`) implements it for the editor, `FileHost` for project files. A new command is one entry
  in `Commands.cpp` plus its function; help, MCP tool and checks follow from it.
- A command that takes several frames (loading a model, playing for a while, a picture) returns a `Reply` with `poll`,
  which is called once per frame until it is finished. The editor never waits for a command.
- `Automation::Server` (`Remote.h`) belongs to the editor and is polled on the main thread after the panels, also while
  the window is minimized (then without pictures and play).
- `McpServer` (`Mcp.h`): JSON-RPC 2.0 over stdin / stdout, one message per line, protocol versions 2024-11-05 to
  2025-11-25. A refused command is a result with `isError`, so the assistant reads the reason. A result with the
  field `image` (path of a PNG) is sent with the picture.
- `Renderer::CaptureFrame` (whole window) and `Renderer::CaptureImage` (the viewport) copy the picture on the GPU
  and call back when the frame is done (`FrameCapture.cpp`).

## Safety

- The switch is **off** until the user turns it on (`<config>/remote_control.json`).
- The server listens on 127.0.0.1 only, on a port the system chooses. Every request carries a random token; a request
  without it gets no answer. A new token is made each time it is switched on.
- Port and token are in `<config>/editors/<process>.json`, readable only by the user (mode 0600; on Windows the
  user's `%APPDATA%`). While remote control is off the file only says which project is open.
- Limits: 8 connections, 16 MB per message, 10 s for a request to arrive.
- Programs of the same user account can read the token: that is the boundary, as for the user's files.

## Limits

- Changes made while the game runs in the editor are gone after `stop`, like those made by hand.
- `test_game` plays the saved files; it says so when the editor has unsaved changes.
- Terrains, navigation areas and animation graphs are written as whole files or in the editor, without commands for
  single steps (only Blueprints have `blueprint_edit`).
- Without a screen, `test_game` needs `xvfb-run`; the editor itself always needs a window.
- One command at a time per MCP server; a running one cannot be cancelled by the client.

Tests: `tests/AutomationTests.cpp` (files, socket, MCP), `Editor_RemoteControl` in `tests/GpuTests.cpp` (running
editor), `UngineCliSmoke` and the package smoke.
