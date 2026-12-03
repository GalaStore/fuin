# Contributing to Fūin

Thanks for helping! A few guidelines keep the project easy to work on.

## Building

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build build && ./build/fuin
```

The build must stay warning-free (`-Wall -Wextra -Wpedantic`); CI builds with warnings as errors on Arch Linux,
with and without `-DFUIN_WITH_KIO=OFF` (platform layer and the backend-free tests, no KDE Frameworks installed).
`sftp://` needs libssh 0.11 or newer (`pacman -S libssh`); without it the build goes on without SFTP, and
`-DFUIN_WITH_SFTP=OFF` leaves it out on purpose.

On Windows, CI builds with MSVC and Qt 6.12 (`.github/workflows/windows.yml`), with warnings as errors and
`FUIN_WITH_KIO=OFF`. From an *x64 Native Tools* prompt with Perl on `PATH` (OpenSSL's build needs it),
`pwsh .github/scripts/windows-deps.ps1 deps` builds libssh and fetches DuckDB at pinned versions; configure with
`-DCMAKE_PREFIX_PATH=%CD%\deps` and put `deps\bin` on `PATH` to run the tests. Windows takes the home and config
folders from the account rather than `HOME`, so there the smoke tests put their fixture under `%TEMP%` and read your
own `fuin.conf`.

## Tests

`-DFUIN_BUILD_TESTS=ON` builds `tests/`: `tst_foldermodel` (QTest, with a fatal `QAbstractItemModelTester`) covers
listing order, hidden/filter, refresh moves, renames, mass deletes and selection. `tst_inspector` checks the preview
parsers on small fixtures generated in the test (CSV delimiter sniffing and column statistics, JSON, JSON Lines,
safetensors, GGUF v2/v3 and ONNX headers, and image sizes read from PNG, JPEG, GIF, BMP and WebP headers). Its Parquet cases read the footers of two small files in `tests/data/`
(written by DuckDB and by pyarrow, with flat, nested and logical types) and compare schema and statistics with what
Apache Arrow reported; they also feed the footer reader damaged files, hand-made malformed footers, every truncation
of the real footers and 20 000 seeded random mutations of them, which must all give an error or a table, never a
crash. Its first rows come from DuckDB (`pacman -S duckdb`), which Fūin loads at run time and never links: the test checks
them when `libduckdb` is installed and is skipped otherwise, and `tst_inspector_noduckdb` runs it with
`FUIN_DUCKDB_LIBRARY` pointing at a missing library to check the note shown without DuckDB. Set
`FUIN_DUCKDB_LIBRARY` to a full path to use a `libduckdb` outside the library search path. For longer fuzzing, `-DFUIN_BUILD_FUZZERS=ON`
builds the libFuzzer target `fuzz_parquet`, whose input is a footer:

```sh
cmake -S . -B /tmp/fuzz -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DFUIN_WITH_KIO=OFF -DFUIN_BUILD_TESTS=ON -DFUIN_BUILD_FUZZERS=ON \
  -DCMAKE_CXX_FLAGS='-fsanitize=fuzzer-no-link,address,undefined' -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined'
cmake --build /tmp/fuzz --target fuzz_parquet && /tmp/fuzz/tests/fuzz_parquet -max_total_time=300 -max_len=8192
``` `tst_secretguard` has a positive and a negative case for every secret file name and token
pattern; token-shaped strings are built at run time so no literal looks like a real key. `tst_config` covers the
`fuin.conf` accessors behind *Ajustes* (automatic values, empty lists, restoring defaults, change signals) against a
throwaway config under `~/.qttest`. `tst_icons` checks the bundled icon font against the icons used in the QML. `tst_dragdrop` checks that a file drag reaches a drop area inside its own pane. `tst_clipboard` checks that copied and cut URL lists come back from the clipboard backend as they went in (KIO's, or on Windows Qt's with Explorer's drop effect). `tst_terminal` checks the terminal launch arguments of `src/platform/Terminal.cpp`, and `tst_foldermodel` also
covers the git branch and dirty count of a folder (it creates a throwaway repository and is skipped without `git`). `tst_paths` checks the path and name rules of POSIX and Windows on every OS: roots and breadcrumbs for `/`, drive letters, UNC shares and paths longer than 260 characters, forbidden characters, trailing dots and spaces, reserved names, and the `\\?\` long path form.
`tst_dirlister` checks the native folder lister and watcher (hidden files, symlinks, refresh diffs, cancellation, applied changes). `tst_filejobs` checks the native file operations engine (metadata kept on copy, conflicts, cancel, permission errors, undo of every operation); `tst_filejobs_volumes` runs its cross-volume move and full-disk cases on a 4 MiB tmpfs mounted in a user namespace (skipped where unprivileged namespaces are off). `tst_trash` checks the native trash with `HOME` and `XDG_DATA_HOME` in a temporary folder, so your own trash is never touched: moving to the trash and undo, listing with the original location and deletion date, restoring (into a folder that is gone, next to an item that took its place, from a volume's `.Trash-$uid` with relative paths, `directorysizes` kept in step), refusing to restore what has no record, emptying, and the `trash:/` listing without KIO. `tst_sftp` starts a throwaway `sshd` (package `openssh`) unprivileged on a free port, with its own host and user keys and `HOME` in a temporary folder, so your `~/.ssh` is never read or written; it checks unknown and changed host keys (asked, saved only when trusted, never saved when changed), a locked key's passphrase, listing (hidden files, symlinks, names with `%`, `#` and `?`), copying both ways with permissions and times, conflicts, rename, new folder and file, moving across and undo, refreshing a remote view after a job, and canceling an upload without leaving a partial file. It is skipped when `sshd` cannot start. Password authentication is not covered: an unprivileged `sshd` cannot check passwords. `tst_recents` checks the history behind `recent:/` with `HOME` and the XDG folders in a temporary folder, so your own history and `recently-used.xbel` are never touched: newest first, duplicates merged, the 200-entry limit, clearing, turning it off, a damaged file, excluded secret names, merging `recently-used.xbel` by date, and the `recent:/` listing skipping what is gone. `tst_placesmodel` checks that the sidebar reloads when a place folder appears or goes. `tst_search` checks the search engine with `HOME` and `XDG_CONFIG_HOME` in a temporary folder, so your own git excludes play no part, on a generated tree whose expected results were captured from `fd` and `rg` as `fuin_search` ran them: case-insensitive names, every kind of ignore file (negation, anchored and folder-only rules, `**`, rules from the folders above, `.gitignore` honoured only inside a repository), hidden entries, secret names left out, symbolic links and a FIFO never followed or read, binary files skipped, content line numbers and text, glob, fuzzy and regular expression matching, the result limit and cancellation; `tst_foldermodel` checks results streaming into the view. `tst_dirlister_watchlimit` checks the fallback when inotify watches run out (skipped without unprivileged user namespaces). `tst_thumbnailer` checks native thumbnails with `HOME` and the XDG folders in a temporary folder, so your own `~/.cache/thumbnails` is never read or written and only a fake thumbnailer runs: the cache's names, keys and permissions, reusing another program's thumbnail, regenerating after a change, failures recorded, `.thumbnailer` files and the cache's own files left alone. `bench_foldermodel` times listing folders in creation and shuffled order; `bench_search` times the search engine against `fd` and `rg`, run with the arguments `fuin_search` used to pass them, on a corpus generated under `/tmp` with a temporary `HOME` (100 000 file names, 20 000 files of 8 KiB), and fails when a name or literal content search takes more than 1.5 times as long (skipped without `fd` or `rg`); `bench_thumbnails` flings through 5 000 photos as a view would and times the UI thread's work per frame, the last screen after stopping, and thumbnailing everything cold and from the disk cache. The `smoke` tests (`tests/smoke.cmake`, a plain CMake script) run the built
`fuin` headless: `--version` (on Linux also checking that `fuin` links no Qt GUI, QML, network, D-Bus or KDE
library), `--context` in Markdown and XML on a generated fixture folder whose `.env` must stay out
of the pack, and `--mcp` (initialize, the 11 `fuin_*` tools, `fuin_read_file` refusing the `.env`, `fuin_search` by name and by content leaving the `.env` out). `smoke_portal`
(`tests/portal_startup.sh`) starts the real xdg-desktop-portal frontend on a private session bus and requires it
to get the FileChooser version from `fuin --portal` within 2 s; it is skipped when xdg-desktop-portal is not installed.
`bench_startup` times `fuin --version` and `fuin --mcp` (median of 21), counts the libraries `fuin` links, and opens
the GUI offscreen on a 50-file folder with `HOME` and the XDG folders in a temporary folder: time to the first frame
(median of 7) and RSS and mapped libraries once idle, the numbers to compare for start-up changes. It fails when
`--version` takes 10 ms or 15 MiB or more, or the first frame 80 ms or more. `fuin` itself links Qt Core only and
`exec`s `fuin-gui` (built next to it, installed to `libexec/fuin/`) for the GUI, so keep GUI, QML and network
libraries out of `fuin_core` and `src/main.cpp`.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_COMPILE_WARNING_AS_ERROR=ON -DFUIN_BUILD_TESTS=ON
cmake --build build
dbus-run-session -- ctest --test-dir build --output-on-failure -LE bench   # what CI runs
ctest --test-dir build -L smoke --output-on-failure                        # smoke tests only
ctest --test-dir build -L bench --verbose                                  # benchmarks: 1k and 10k listed, 5k thumbnails, search vs fd and rg, start-up
./build/tests/bench_foldermodel 100000                                     # any sizes as arguments
./build/tests/bench_thumbnails 20000                                       # any photo count
./build/tests/bench_startup ./build/fuin                                   # start-up time, idle RSS
```

The smoke tests set
`QT_QPA_PLATFORM=offscreen` themselves and run with a throwaway `HOME`, so they need no display and never read your
Fūin config. Each test creates its own temporary directory. Changes to `FolderModel` should keep the tests green and
come with the benchmark numbers before and after.

## Code style

- C++20, Qt 6 idioms. `QT_NO_KEYWORDS` is on: use `Q_SIGNALS`, `Q_SLOTS`, `Q_EMIT`.
  `QT_NO_CAST_FROM_ASCII` is on: use `u"…"_s` / `QStringLiteral`.
- Anything that touches the file system goes through the platform layer (`src/platform/`); KIO types are only
  included under `src/platform/kio/`, so remote URLs, the trash and undo keep working. Never block the GUI thread: use
  platform jobs or `QtConcurrent`.
- Local paths are in Qt's form (`/` separators, also `C:/` and `//server/share` on Windows). Roots, breadcrumbs and
  valid names come from `src/platform/Paths.h`, and the UI shows paths with `QDir::toNativeSeparators`; for parents,
  completion and name checks QML asks `AppInfo` or `FileOps` instead of cutting paths at `/`.
- QML: small components, colours only from `Theme` roles, durations through `Theme.dur(ms)` so the
  "no animations" setting is honoured. Avoid naming QML files like Qt Quick Controls types (`Pane`, `Page`…).
- Code and comments in English. UI strings are English source text wrapped in `qsTr()` (QML) or `tr()` /
  `QCoreApplication::translate()` (C++); see [Translations](#translations).
- Format C++ with `clang-format` (WebKit-ish, 4 spaces, 160 columns) if you have it.

## Icons

Icons are Material Symbols written as ligature names (`Icon { text: "folder_open" }`). Fūin bundles only the ones it
uses, as `assets/fonts/FuinIcons.ttf`, so no system font is needed. After using a new icon name in `qml/` or `src/`, run
`tools/subset-icons.sh` (it needs the full *Material Symbols Rounded* variable font, by default the one from the Arch
package `ttf-material-symbols-variable`, and installs `fonttools` into a throwaway virtual environment) and commit
`assets/fonts/FuinIcons.ttf` and `assets/fonts/icons.txt`. `tst_icons` fails when an icon used in the QML is missing from
the subset. The font is © Google, Apache-2.0 (`assets/fonts/LICENSE-MaterialSymbols.txt`).

## Translations

English is the source language. Translations live in `i18n/fuin_<lang>.ts`; the build compiles them with `lrelease`
(package `qt6-tools`) and Fūin loads the one that matches the system locale, falling back to English. Only the GUI is
translated: `fuin --mcp` and `fuin --context` always print English.

- Mark new strings with `qsTr("…")` in QML/JS and `tr("…")` in C++ (`QCoreApplication::translate("Context", "…")`
  outside a `QObject`). Use `%1` placeholders instead of concatenating pieces.
- After changing strings, refresh the `.ts` files with `cmake --build build --target update_translations`.
- Translate in Qt Linguist (`/usr/lib/qt6/bin/linguist i18n/fuin_es.ts`) or any `.ts` editor and rebuild.
- To add a language, add `i18n/fuin_<lang>.ts` to `TS_FILES` in `CMakeLists.txt`, run `update_translations` and
  translate the new file.
- Check the result with `LANG=es_ES.UTF-8 fuin` (or your locale).

## Developer automation

Set `FUIN_DEV=1` to enable the `dev` IPC command, used to script the UI and take screenshots:

```sh
FUIN_DEV=1 QT_QPA_PLATFORM=offscreen fuin ~/some/folder &
echo '{"cmd":"dev","view":"list","panel":"ai","grab":"/tmp/shot.png"}' | socat - UNIX-CONNECT:$XDG_RUNTIME_DIR/fuin.sock
```

Screenshots in `docs/screenshots/` must not contain personal data — use a throwaway folder such as the
sample generated by the commands in `docs/DESIGN.md`.

## Commits & pull requests

- One topic per pull request; describe what changed and how you tested it.
- Commit messages: imperative mood, short subject (`preview: show Parquet row groups`).
- Add user-visible changes to the `Unreleased` section of [CHANGELOG.md](CHANGELOG.md)
  ([Keep a Changelog](https://keepachangelog.com/en/1.1.0/) format); releases move it under the new version.
- New MCP tools need a JSON schema, annotations (`readOnlyHint` / `destructiveHint`) and must respect the
  roots sandbox, the secret guard and the GUI confirmation for writes.

## Releases

Pushing a `v*` tag runs the [Release workflow](.github/workflows/release.yml): it checks that the tag matches the
version in `CMakeLists.txt` and the metainfo, builds and tests on Arch Linux, and publishes the GitHub Release with
the version's `CHANGELOG.md` section as notes. Checklist for `x.y.z`:

1. In a pull request:
   - `CHANGELOG.md`: rename `[Unreleased]` to `[x.y.z] - YYYY-MM-DD`, add an empty `[Unreleased]` above it and
     update the compare links at the bottom.
   - `CMakeLists.txt`: `project(fuin VERSION x.y.z …)`.
   - `packaging/io.github.galactuuus.fuin.metainfo.xml`: add `<release version="x.y.z" date="YYYY-MM-DD"/>` first.
   - Preview the notes with `.github/scripts/release-notes.sh x.y.z`.
2. Once it is merged and CI is green, tag `main` and push the tag:
   `git tag -a vx.y.z -m "Fūin x.y.z" && git push origin vx.y.z`.
3. Check the release on GitHub; edit its text there if you want a short introduction.
4. Packaging, in a follow-up pull request: set `pkgver=x.y.z` and `pkgrel=1` in `packaging/PKGBUILD`, run
   `updpkgsums` (from `pacman-contrib`) and `makepkg --printsrcinfo > .SRCINFO` in `packaging/`, then update the AUR
   package.
