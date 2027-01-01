# Ungine
English · [Deutsch](README.de.md)

A game engine with an editor: you build worlds, games in 3D and in 2D, and finished programs that you can pass on. It is
for everyone who wants to make games, also without programming, and runs on Windows 10/11 and Linux.

![The editor: a fox at a campfire in the evening, trees and mountains behind it, the scene's objects on the left and the settings of the chosen tent on the right](docs/images/editor.png)

## Download
The easiest way is the [Creative Hub](https://github.com/spoerkfabian-oss/Creative-Hub): it installs and updates the
whole suite. Or take the newest file from the [releases](https://github.com/spoerkfabian-oss/Ungine/releases/latest):

| System | File |
|---|---|
| Windows 10/11 | `Ungine-…-windows-x64.exe` (setup), or `Ungine-…-windows-x64.zip` to unpack anywhere |
| Ubuntu 24.04 or newer, Zorin OS 18, Mint 22, Debian 13 | `Ungine-…-linux-amd64.deb` |
| Fedora and other Linux systems | `Ungine-…-linux-x64.tar.gz`: unpack it and start `bin/UngineEditor` |

Ungine needs a graphics card with a current driver (Vulkan 1.3). It looks for updates itself; projects and settings stay.

> The Windows files are not signed, so Windows may warn you: "More info", then "Run anyway". Only do this with files
> from this repository's Releases page. GitHub Actions builds them from the source code here; compare the SHA-256 on
> the release page if you want to be sure.

## Highlights
- **Landscapes that make themselves.** Choose hills, mountains, an island, mesas or dunes. Water shapes them, grass and snow lie where they belong, and you go on with the brush.

  ![A mountain landscape made by the generator, with its steps in a list on the right](docs/images/landscape.png)
- **Rules without programming.** In Blueprints you connect boxes: when the player touches the coin, a sound plays and
  the coin disappears.

  ![A Blueprint: five connected boxes that make a coin collectable](docs/images/blueprint.png)
- **2D and 2.5D, too.** Paint levels from tiles, let pictures move, and start from a ready-made platform game.

  ![A 2D platform game in the editor: a figure, coins and platforms in front of blue hills](docs/images/2d.png)
- **Light and materials like in big games.** Soft shadows, reflections, fog with rays of light, and surfaces that you put
  together from boxes.

  ![The material window: connected boxes on the left, a glowing blue ball as the preview on the right](docs/images/material.png)
- **A book that helps.** The learning book in the editor shows you where to click and can do each step for you, in
  English and German.

  ![The learning book in the editor, with the buttons "Show me" and "Do it for me"](docs/images/book.png)

Physics, 3D sound, animation, particles, enemies that see and hear, menus, save games and large worlds are included as well.

## Use
1. Start Ungine and create a project, for example from the template *Basic Scene*.
2. Click the cap at the top right: the learning book begins with a tour of the editor.
3. Put something into the world with *Add*, and press *Play* to try your game.
4. *Build > Package project...* makes a folder that runs without Ungine.

All functions are in the [guide](docs/GUIDE.md).

## Build from source
You need CMake 3.25 or newer, Visual Studio 2022 (on Linux GCC 13 or Clang) and the Vulkan SDK. CMake downloads all libraries.

```bash
cmake -B build -G "Visual Studio 17 2022"
cmake --build build --config Release
```

The Visual Studio start project is `UngineEditor`.

- [docs/build-and-test.md](docs/build-and-test.md): Linux, options, packages, tests and releases
- [docs/](docs/README.md): how every part works
- [ROADMAP.md](ROADMAP.md) and [MEMORY.md](MEMORY.md): plan, decisions and lessons
- [CLAUDE.md](CLAUDE.md): rules for working on this repo

## Timesaver
Ungine has [Timesaver](https://github.com/spoerkfabian-oss/Timesaver) built in: it shows what each part of a frame costs
and why a game stutters. The [guide](docs/GUIDE.md#monitoring-with-timesaver) tells how to switch it on. For a quick look,
*View > Load* shows processor and graphics card in the editor itself.

## The suite
| App | What it is | Systems |
|---|---|---|
| [Creative Hub](https://github.com/spoerkfabian-oss/Creative-Hub) | Installs, updates and starts the suite | Windows, Linux |
| [Ungine](https://github.com/spoerkfabian-oss/Ungine) | Game engine with editor | Windows, Linux |
| [Musiton](https://github.com/spoerkfabian-oss/Musiton) | Digital audio workstation | Windows, Linux |
| [Soundify](https://github.com/spoerkfabian-oss/Soundify) | Wavetable synthesizer, app and plugin | Windows, Linux |
| [Ambiton](https://github.com/spoerkfabian-oss/Ambiton) | Foley and sound-effect synthesizer | Windows, Linux |
| [Timesaver](https://github.com/spoerkfabian-oss/Timesaver) | Profiler for code and frames | Windows, Linux |
| [Knowlify](https://github.com/spoerkfabian-oss/Knowlify) | Notes and canvas | Windows, Linux |
| [SysMon](https://github.com/spoerkfabian-oss/SysMon) | System monitor | Linux |
| [Vaultiton](https://github.com/spoerkfabian-oss/Vaultiton) | Archive for presets and assets | Windows, Linux |

## Licence
Either of these, as you prefer: [Apache License, Version 2.0](LICENSE-APACHE) or [MIT licence](LICENSE-MIT).
Contributions are accepted under the same two licences, without further conditions.

The licences of the libraries used are installed in `licenses/`. The editor contains the fonts Roboto and Material Icons
([Apache License 2.0](resources/fonts/)). The sample models are from the Khronos glTF Sample Assets
([CC0 or CC-BY 4.0](assets/models/LICENSE.md)), the fox in the pictures as well: model by PixelMannen (CC0), movement by
tomkranis (CC-BY 4.0), glTF conversion by @AsoboStudio and @scurest (CC-BY 4.0). The sample sounds are [CC0](assets/sounds/LICENSE.md).
