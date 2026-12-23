# Command line and MCP server (`apps/cli`)

`UngineCli` works on projects without the editor: it creates projects, changes scenes, prefabs and
Blueprints, checks everything, runs the game and packages it. The same commands are offered to AI
assistants such as Claude Code over MCP (Model Context Protocol).

## Set up for Claude Code

The `.deb` installs the command as `ungine-cli`. Once, for all your folders:

```bash
claude mcp add --scope user ungine -- ungine-cli mcp
```

With the setup or an archive, give the full path of the program instead, for example
`claude mcp add --scope user ungine -- "C:\Program Files\Ungine\bin\UngineCli.exe" mcp`. Start Claude
Code in the project folder, or name the project in the request. Other MCP clients start the program
`ungine-cli` with the argument `mcp`; `--project <file>` fixes the project for the server.

An open editor does not notice files that change underneath it: save and close the scene first, and
open it again afterwards.

## Usage

```bash
ungine-cli help                       # all commands
ungine-cli help add_entity            # arguments of one
ungine-cli create_project --location ~/games --name Demo --template Physics
ungine-cli list_entities --scene Content/Scenes/Main.scene.json
ungine-cli add_entity --json '{"scene": "Content/Scenes/Main.scene.json", "name": "Lamp",
  "transform": {"position": [0, 3, 0]}, "components": {"light": {"type": "point", "intensity": 20}}}'
ungine-cli run_project --frames 200   # result, log and a screenshot
```

Arguments are `--name value`, `--json '{...}'` or `--json @file`; both can be mixed. Results are JSON on
stdout, the engine's log goes to stderr. Exit code: 0 done, 1 refused or failed, 2 wrong command line.
The project is `--project <file or folder>`, else the one of the current folder.

| Area | Commands |
|---|---|
| Projects | `project_templates`, `create_project`, `project_info`, `set_project`, `check_project`, `open_editor` |
| Files | `import_file`, `read_asset`, `write_asset` (materials, particles, animation graphs, sound cues, types, …) |
| Scenes and prefabs | `create_scene`, `list_entities`, `get_entity`, `add_entity`, `set_entity`, `remove_entity`, `scene_settings`, `component_types` |
| Blueprints | `blueprint_node_types`, `read_blueprint`, `blueprint_node`, `edit_blueprint` |
| Running and shipping | `run_project`, `package_project` |

## How it works

- **One list of commands** (`Commands.h`): name, description, parameters and function. The command line,
  the MCP tool list (`Mcp.cpp`) and the argument checks all come from it. A new command is one entry.
- **Files are changed as JSON**, not loaded and saved by the engine: loading needs the models and with
  them a graphics device. What a command does not touch stays as it is.
- **The engine decides what is valid.** Components are read by the scene reader, and every value given must
  come back the same (`CompareAccepted`); a misspelled field or an impossible value is refused with the
  reason. A changed file is first written next to the original under another name and loaded there; only then
  it replaces the original (`WriteChecked`).
- **Paths** in arguments and results start at the project folder; files store them relative to themselves.
  Commands write only inside the project, and content only below `Content/` (`import_file` reads from
  anywhere).
- **Entity ids are text**: they are 64-bit numbers, which many JSON readers would round.
- `run_project` starts `UnginePlayer` (`--frames`, `--scene`, `--screenshot`); without a screen it uses
  `xvfb-run` if that is installed.
- The MCP server speaks JSON-RPC 2.0 over stdin/stdout, one message per line. A refused command is a
  result with `isError`, so that the assistant can read the reason and try again.

## Limits

- It works on files. It does not control an open editor, and undo is what the version control offers.
- `scene_settings` cannot report misspelled names inside renderer, physics and camera.
- Overrides of prefab instances, terrain and the node entities of a model with parts are made in the editor.
