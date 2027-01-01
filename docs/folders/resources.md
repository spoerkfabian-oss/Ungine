# Folder `resources/`

Application icons and operating-system integration files. Installed to `bin/resources/` (the Linux
script to `bin/`).

| File | Purpose |
|---|---|
| `ungine.png` | 256 × 256 application icon (Linux menu entry and file-type icon) |
| `ungine.ico` | Windows icon (executables, installer, `.ungineproj` files) |
| `fonts/` | Editor fonts, embedded into the Editor library: Roboto Regular/Bold (Latin, Greek, Cyrillic) and the used Material Icons, cut with fonttools' `pyftsubset`; both Apache 2.0 (license files next to them). A new icon needs a new subset and its constant in `Editor/UiTheme.h` |
| `book/` | Chapters and pictures of the [learning book](../learning-book.md), German and English; installed to `bin/book/` |
| `windows/editor.rc.in` | The editor's resources: icon, name and version (filled in by CMake) |
| `windows/ungine.rc` | Resource script that embeds `ungine.ico` into UnginePlayer and Sandbox |
| `linux/ungine-editor.desktop.in` | Desktop entry template; `@BIN@` is replaced with the install's `bin/` path. `StartupWMClass=Ungine` matches `WindowDesc::appId`: the dock shows this icon for the running window |
| `linux/make-deb.sh` | Turns an unpacked TGZ into the `.deb`: `/opt/ungine`, command `ungine`, menu entry, icons, file type, and the marker `/opt/ungine/package` for the self-updater |
| `linux/ungine.metainfo.xml` | AppStream description of the `.deb` (software centres) |
| `linux/ungine-mime.xml` | MIME type `application/x-ungine-project` for `*.ungineproj` |
| `linux/install-desktop-integration.sh` | Registers the menu entry, icons and file type for the current user (XDG data directory) and makes UngineEditor the default handler |

- The window icon is drawn procedurally at runtime (`EngineIcon` in `Core/Window`) with the same
  design as these files; change both together.
- On Windows the NSIS installer registers the `.ungineproj` association itself
  (`cmake/Package.cmake`); the `.deb` brings its own, and `install-desktop-integration.sh` is the counterpart for the TGZ package. Run it from the
  unpacked `bin/` folder:

  ```
  ./install-desktop-integration.sh
  ```
