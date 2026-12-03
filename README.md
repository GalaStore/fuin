# Fūin

**A fast, keyboard-first file manager for Linux, built on Qt 6 Quick and KDE's KIO — with
first-class previews for data and ML files, one-key context packs for LLM chats, and an MCP
server so coding agents can see (and, with your permission, act on) the folder you are looking at.**

> 🇪🇸 [Leer en español](README.es.md)

*Fūin* (封印, "seal") is the sealing jutsu from Naruto used to store things inside scrolls — here, your files.

![Main view](docs/screenshots/main.png)

## Features

**File management (KIO everywhere)**
- Tabs, split view (F3) with copy/move to the other pane (F5/F6), grid · list · Miller columns.
- Breadcrumb path bar that turns into an editable field (Ctrl+L) with Tab completion. On Windows, `C:\`, other drives and `\\server\share` are roots in the breadcrumbs and *Up*; typing `D:` opens the drive root; the UI shows native separators. Names that the OS forbids (on Windows also `\ : * ? " < > |`, trailing dots or spaces, and reserved names like `CON`) are rejected with a clear error. The Windows lister and file engine use `\\?\` long paths (written, not compiled yet). `sftp://` works in every build through libssh (host-key check against `~/.ssh/known_hosts`, ssh-agent / key / password prompts, copy and preview with the native engine). `smb://` goes through the OS on Windows and macOS; on Linux it still uses KIO, as do other remote URLs (`mtp:/`, `remote:/`…). The *Recent* place is Fūin's own history (`recent.json` next to `fuin.conf`, the newest 200 local paths), merged with the OS's recent documents (`recently-used.xbel` on Linux) and listed as `recent:/`. *Ajustes → Places* can turn it off or clear it; names the secret guard flags are never recorded.
- Sidebar with places, project folders, removable drives (UDisks2 on Linux, with usage bars and mount/eject; `QStorageInfo` for network shares and when UDisks2 is not running), network and trash. Bookmarks stay in `fuin.conf`.
- Thumbnails are made natively: images by Qt at the target size, videos and PDFs through installed `.thumbnailer` programs (`ffmpegthumbnailer`, `evince` or `papers`). On Linux they follow the freedesktop.org cache (`~/.cache/thumbnails`, shared with other file managers). Visible items are done first; requests for items scrolled away are dropped.
- Copy / move / delete / rename / new folder of local files run in an own engine (progress, speed, time left, pause, cancel, and a conflict dialog). Local items go to the system trash (`QFile::moveToTrash`); undo puts them back, and the trash view shows the deletion date and the original folder. KIO builds also list, restore and empty `trash:/` through KIO, and still serve other remote protocols. **Undo** (Ctrl+Z) uses Fūin's own history.
- Drag & drop (same device → move, else copy), clipboard interoperable with Dolphin & co., *Open with…* (Linux runs the application's `.desktop` `Exec` line itself; Windows and macOS use the shell / LaunchServices).
- Local folders refresh themselves: inotify applies additions, deletions, updates and in-folder renames without a full relist (a 100 ms check gathers a burst). The sidebar watches the folders that hold its places. Without KIO this still works. Remote SFTP folders are not watched.
- Type-to-filter, recursive search in process (no `fd` or `rg`): names as a substring, or as a glob when the query contains `*` or `?`; hidden entries, `.git` and ignore-file rules are honoured; results stream in and a newer query cancels the running one. MCP `fuin_search` uses the same engine and also offers fuzzy names and content search (literal or regex, skipping binary files). Hidden files toggle (Ctrl+H).
- Git awareness: branch + dirty count badges on repositories, repo chip in the path bar.
- Context-menu actions: terminal here (kitty, foot, alacritty, wezterm, konsole, gnome-terminal), open in your editor
  (Cursor, VS Code, Zed, Kate…), copy path.

**Previews**
- Code with syntax highlighting (KSyntaxHighlighting), Markdown rendered, images, video/PDF posters.
- **Tables**: CSV/TSV (delimiter sniffing), JSON, JSONL and **Parquet** — schema, row count, nulls, min/max
  (exact from an in-house footer reader, no data scan and no Apache Arrow). The first rows come from DuckDB, loaded at run time only when you open the *Data* tab (or when MCP/`--context` asks for samples); without DuckDB the schema still shows, with a note. *Copy SQL*, *Open in DuckDB*, *Copy schema*.
- **ML models**: safetensors, GGUF (v2/v3: architecture, context length, quantization, tensors) and ONNX headers —
  parameter counts and dtypes without loading weights. Hugging Face cache and Ollama models appear in the sidebar.
- Folders: item counts, project type detection (Python, Node, Rust, dbt, Airflow, CMake…), README rendered.

**AI features**
- **Context for AI** (Ctrl+Shift+I): bundles the selection or current folder into one Markdown or XML document
  (tree + files) and copies it. Respects `.gitignore`, skips lockfiles/binaries, includes **schemas instead of raw
  data** for Parquet/large CSV/model files, and shows the token estimate. Also available as `fuin --context`.
- **MCP server** (`fuin --mcp`): agents can get your current view and selection, list, read, search (names or
  contents), inspect data/model files, build context packs and reveal files in the window. Writes (create folder,
  copy, move, trash) are **off by default**; when enabled, every change asks you in the GUI and is undoable.
- **Secret guard**: `.env`, keys, tokens, credentials, and files whose content looks like a secret get a 🔑 badge
  and are never put into context packs or returned to agents.
- *Ask your files* (semantic search with local Ollama embeddings) is designed but disabled in this release — see
  [docs/DESIGN.md](docs/DESIGN.md).

**Looks**
- Rounded, clean cards; Material 3 colour roles. Optional live theming from a [matugen](https://github.com/InioX/matugen)
  JSON file (cross-fades when your wallpaper changes); otherwise a built-in dark theme.
- Respects an optional shell settings file for animations on/off and speed.

## Install

### Arch Linux

```sh
sudo pacman -S --needed base-devel cmake ninja extra-cmake-modules qt6-base qt6-declarative qt6-svg qt6-tools \
  kio kio-extras kcoreaddons syntax-highlighting
# optional but recommended
sudo pacman -S --needed git duckdb ffmpegthumbnailer evince kimageformats
```

Then either build the package (`cd packaging && makepkg -si`, which builds the latest release) or build from source:

### From source (any distro)

Requirements: CMake ≥ 3.22, a C++20 compiler, Qt ≥ 6.6 (Core, Gui, Widgets, Qml, Quick, QuickControls2,
Concurrent, Network, Svg), KDE Frameworks 6 (KIO, CoreAddons; SyntaxHighlighting optional). Drives use UDisks2 on Linux (no direct Solid or KService dependency).
Optional: libssh ≥ 0.11 for `sftp://` (the build continues without it), and `duckdb` at run time for the first rows of a Parquet preview (the schema still shows without it). The icon font is bundled. Parquet metadata is read in house; Apache Arrow is not a dependency, and the `FUIN_WITH_PARQUET` option is gone.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=$HOME/.local
cmake --build build
cmake --install build
```

| CMake option | Default | Effect |
|---|---|---|
| `FUIN_WITH_SYNTAX` | `ON` | Syntax highlighting if KSyntaxHighlighting is found |
| `FUIN_WITH_SFTP` | `ON` | `sftp://` through libssh if libssh ≥ 0.11 is found; without it, or with `-DFUIN_WITH_SFTP=OFF`, SFTP is left out |
| `FUIN_WITH_KIO` | `ON` (Linux) | Use KDE Frameworks (KIO) through the platform layer; forced `OFF` elsewhere. With `OFF` the command-line `fuin` still builds; on Windows, `fuin-gui` also builds (Qt clipboard and `ShellExecuteExW`). Linux and macOS without KIO still stop before the GUI, because they have no `Launcher::open` |
| `FUIN_WITH_PORTAL` | `ON` (Linux) | Build `fuin --portal` and install its portal and D-Bus service files |
| `FUIN_BUILD_TESTS` | `OFF` | Build the CTest tests and the listing benchmark (never installed) |

> **Arch Linux:** Fūin no longer links Apache Arrow, so a system update that bumps Arrow's soname does not require a rebuild. Install `duckdb` if you want the first rows of a Parquet preview; the schema and statistics still show without it.

### Tests

```sh
cmake -S . -B build -DFUIN_BUILD_TESTS=ON && cmake --build build
dbus-run-session -- ctest --test-dir build --output-on-failure -LE bench
./build/tests/bench_foldermodel 1000 10000 100000   # listing benchmark, prints ms per size and order
```

### Windows

CI runs a **Windows (MSVC, Qt 6)** job on `windows-latest` (`.github/workflows/windows.yml`): MSVC, Qt 6.12, `FUIN_WITH_KIO=OFF`, warnings as errors. It builds `fuin.exe` and `fuin-gui.exe`, runs the tests, deploys them with `windeployqt` plus libssh, OpenSSL, DuckDB and the MSVC runtime, starts the GUI with only `System32` on `PATH`, and uploads the `fuin-windows-x64` artifact. The job is not a required check yet.

To build the pinned dependencies locally, from an *x64 Native Tools* prompt with Perl on `PATH`:

```bat
pwsh .github\scripts\windows-deps.ps1 deps
```

Then configure with `-DCMAKE_PREFIX_PATH=%CD%\deps` and put `deps\bin` on `PATH` to run the tests. See [CONTRIBUTING.md](CONTRIBUTING.md). On Windows, `fuin-gui` builds without KIO. The artifact has not been started on a clean Windows 10/11 machine; the System32-only PATH start on the runner is the stand-in so far.

Without a D-Bus session bus the rename test is skipped. See [CONTRIBUTING.md](CONTRIBUTING.md#tests).

## Usage

```sh
fuin [folder|file|url]        # open (reuses the running instance, new window)
fuin --reveal ~/file.csv      # open its folder and select it
fuin --preview ~/data.parquet # …and show the preview
fuin --new-window
fuin --context [--format markdown|xml] paths… | wl-copy   # context pack to stdout
fuin --mcp                    # MCP server on stdio
fuin --portal                 # file chooser portal backend (started by D-Bus, not by hand)
```

`fuin` is a small Qt-Core-only command line: it answers `--version`, `--mcp` and `--context` itself (about 1.7 ms and 11 MiB for `--version`) and starts `fuin-gui` for everything else, including `--portal` (`execv` on Linux; `QProcess::startDetached` on Windows). On Linux, `fuin-gui` is installed to `libexec/fuin/`; on Windows, `fuin-gui.exe` is a GUI-subsystem program installed next to the console `fuin.exe` (where the Qt DLLs are). Packagers must install both. The desktop file and the portal service still start `fuin`. The QML is compiled ahead of time; settings, simple dialogs and the columns view are built on first use. `bench_startup` tracks `--version`, `--mcp`, linked libraries and time to the first frame (the 80 ms first-frame target is not met yet: about 138–151 ms on the reference machine).

### Connect an agent (MCP)

Claude Code:

```sh
claude mcp add --scope user fuin -- fuin --mcp
```

Cursor (`~/.cursor/mcp.json`) and other clients:

```json
{ "mcpServers": { "fuin": { "command": "fuin", "args": ["--mcp"] } } }
```

On Windows, clients must start the console program `fuin.exe`, not `fuin-gui.exe`. A Windows CI job now builds both executables (see [Windows](#windows) above); they are not yet released, and have not been started on a clean Windows 10/11 machine. Claude Desktop (`%APPDATA%\Claude\claude_desktop_config.json`) and Cursor (`.cursor\mcp.json`):

```json
{ "mcpServers": { "fuin": { "command": "fuin.exe", "args": ["--mcp"] } } }
```

If `fuin.exe` is not on `PATH`, use its full path. Point the Start menu shortcut and file associations at `fuin-gui.exe`.

Tools: `fuin_get_current_view`, `fuin_list_directory`, `fuin_read_file`, `fuin_search`,
`fuin_inspect`, `fuin_context_pack`, `fuin_reveal`, and (write, confirmation required)
`fuin_create_folder`, `fuin_copy`, `fuin_move`, `fuin_move_to_trash`.
Agents only see paths under `mcp/roots` (default: your home folder).

### System file chooser (portal)

Fūin can be the *Open* / *Save* dialog of other apps through xdg-desktop-portal: Flatpak apps, and apps set to use
the portal (for example Firefox with `widget.use-xdg-desktop-portal.file-picker = 1`). The install adds two files:

- `share/xdg-desktop-portal/portals/fuin.portal`
- `share/dbus-1/services/org.freedesktop.impl.portal.desktop.fuin.service`, which starts `fuin --portal` on demand
  (it exits after 10 idle minutes)

Both work under `/usr` (package) and under `~/.local`: xdg-desktop-portal 1.22 also reads
`~/.local/share/xdg-desktop-portal/portals`. Older versions only read `/usr/share/xdg-desktop-portal/portals`, so copy
`fuin.portal` there with `sudo`. Do not set `XDG_DESKTOP_PORTAL_DIR`: it hides every other portal.

Then pick Fūin for the FileChooser in `~/.config/xdg-desktop-portal/portals.conf`, or in `<desktop>-portals.conf`
(for example `hyprland-portals.conf`), which wins when it exists. Keep your other `[preferred]` lines:

```ini
[preferred]
org.freedesktop.impl.portal.FileChooser=fuin
```

and restart the portal: `systemctl --user restart xdg-desktop-portal`. Only local folders can be picked.

### Keyboard

| Keys | Action | Keys | Action |
|---|---|---|---|
| Ctrl+L | edit path | Ctrl+F | search (recursive) |
| *type* | filter as you type | Ctrl+H | hidden files |
| Ctrl+T / Ctrl+W | new / close tab | Ctrl+Tab | next tab |
| F3 | split view | F5 / F6 | copy / move to other pane |
| Space · F9 | preview pane | Ctrl+I | AI panel |
| Ctrl+Shift+I | copy context for AI | F2 | rename |
| Delete | move to trash | Shift+Delete | delete permanently (asks) |
| Ctrl+Z | undo | Ctrl+Shift+N | new folder |
| Ctrl+1/2/3 | grid / list / columns | Ctrl+ +/- | icon size |
| Alt+←/→/↑ | back / forward / up | Ctrl+Alt+T | terminal here |
| Alt+Enter | properties | F1 | all shortcuts |

## Configuration

`$XDG_CONFIG_HOME/fuin/fuin.conf` (INI, created on first change; settings saved under the
pre-release name are migrated automatically on first start):

```ini
[apps]
terminal=kitty          ; default: $TERMINAL, then first found of xdg-terminal-exec, kitty, foot, alacritty, wezterm, konsole, gnome-terminal
editor=cursor           ; default: first found of cursor, code, codium, zed, kate
[theme]
colorsFile=~/.cache/matugen/colors.json   ; optional Material 3 colours (matugen JSON); watched live
shellSettingsFile=~/.config/myshell/settings.json ; optional {"appearance":{"animations":true,"animationSpeed":1}}
[appearance]
animations=true
animationSpeed=1.0
[places]
projects=~/Dev, ~/Projects
extra="Wallpapers|~/Pictures/Wallpapers|wallpaper"
[mcp]
roots=~
allowWrite=false
```

**Ajustes** (⋮ menu or Ctrl+,) edits every key above without opening the file: *General* (terminal and
editor, showing what automatic detection picks), *Places* (project folders and extra places), *Appearance*
(animations, speed, colours file and shell settings file) and *Agents (MCP)* (roots and the write permission).
Changes are saved to `fuin.conf` and apply right away; clearing a field or *Restore defaults* removes the key.
Fūin only reads the shell settings file and never writes to it.

Its *Aplicaciones por defecto* page sets the default application for each file type, with every installed
candidate. On Linux, changes go to `$XDG_CONFIG_HOME/mimeapps.list` (the XDG standard, shared with GLib, xdg-utils and KDE; a
symlinked file is written through). `kbuildsycoca6` is no longer needed. On Windows, choosing a default opens the system's
*Open with* dialog, because only the user may change one there. On macOS, LaunchServices sets the default by UTI.
The file context menu's *Cambiar app por defecto…* opens the page on that file's type.

Outside Plasma, KIO's `TerminalApplication` (used for `Terminal=true` apps such as vim) is usually unset and
defaults to Konsole. On start, if it is missing or not installed, Fūin writes its own terminal to
`~/.config/fuinrc` (never `kdeglobals`); choosing a terminal in *Ajustes* updates it too.

The colours file may also be given with `FUIN_COLORS=/path/colors.json`. Both flat role maps
(`{"primary": "#…", "surface": "#…"}`, snake_case or camelCase) and matugen's `{"colors": {"dark": {…}}}` work.

## Architecture

C++ for everything that touches the file system (KIO jobs, `KCoreDirLister`, KFileItem,
all behind the platform layer; local folders are listed, watched, copied, searched and trashed natively, thumbnails are native with the freedesktop.org cache, path roots, breadcrumbs and name rules live in `src/platform/Paths.h`, drives come from UDisks2/`QStorageInfo`, `sftp://` goes through libssh, KIO serves other remote URLs; Parquet footers are read in house, with optional DuckDB at run time for the first rows), QML for the UI (compiled ahead of time). The command-line `fuin` links only Qt Core and lives in `src/app/main.cpp`; the window is a separate `fuin-gui`. See [docs/DESIGN.md](docs/DESIGN.md).

```
src/app      Config, Theme (M3 roles + live reload), AppInfo; command-line `fuin` (Qt Core only)
src/fs       FolderModel, FileOps (jobs + undo), PlacesModel (drives), thumbnails, Search (in-process name and content search)
src/platform interfaces for listing, file jobs, trash, recents, launching, default apps, drives, thumbnails; Paths (POSIX and Windows roots, breadcrumbs and name rules); native folder listers, watchers, file-operation engines, trash, recents, volumes, default apps, thumbnails and SFTP (libssh) backends per OS, other backends in src/platform/kio
src/preview  Inspector (CSV/JSON, in-house Parquet footer, optional DuckDB rows, safetensors/GGUF/ONNX/…), Previewer, CodeHighlighter
src/ai       ContextPacker, SecretGuard, McpServer
src/ipc      single-instance socket (CLI --reveal, MCP ↔ GUI confirmations)
qml/         the interface (AOT-compiled into fuin-gui; settings, simple dialogs and the columns view are lazy)
```

## Roadmap

See [ROADMAP.md](ROADMAP.md) and the pinned [Roadmap issue](https://github.com/GalaStore/fuin/issues/1).

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Bug reports and pull requests are welcome. More documentation is in the
[wiki](https://github.com/GalaStore/fuin/wiki); security issues: [SECURITY.md](SECURITY.md).

## License

[MIT](LICENSE). The bundled icon font (`assets/fonts/FuinIcons.ttf`) is a subset of Material Symbols Rounded,
© Google, Apache-2.0; see [assets/fonts/LICENSE-MaterialSymbols.txt](assets/fonts/LICENSE-MaterialSymbols.txt).
