# Changelog

All notable changes to Fūin are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added

- Platform abstraction layer (`src/platform/`) with small interfaces for listing folders, file jobs and undo, the trash,
  the clipboard, launching and default applications, drives and thumbnails. The new CMake option `FUIN_WITH_KIO`
  (default `ON` on Linux, forced `OFF` elsewhere) selects the KIO backend in `src/platform/kio/`; with `OFF` KDE
  Frameworks are not searched and only the platform layer and the tests that need nothing else are built, until the
  native backends land ([#16](https://github.com/GalaStore/fuin/issues/16)).
- CI builds and tests with `FUIN_WITH_KIO=OFF` on an Arch image without any KDE Frameworks packages.
- `sftp://` in every build through libssh instead of KIO's sftp worker: a `RemoteFs` interface in the platform layer
  with an SFTP backend (CMake option `FUIN_WITH_SFTP`, on by default; without libssh 0.11 or newer the build goes on
  without it). Other remote protocols still go through KIO in KIO builds. The server's key is checked against
  `~/.ssh/known_hosts`: an unknown key is shown with its SHA-256 fingerprint and saved only once trusted, a changed key
  is warned about and can be trusted for that connection only, never saved. Authentication tries ssh-agent, then the
  key files (`~/.ssh/id_*` and the `IdentityFile`s of `~/.ssh/config`, asking for a locked key's passphrase), then a
  password (also over keyboard-interactive); passwords and passphrases are asked in a dialog, used for the attempt
  and wiped, never stored or logged. One session is shared per server, port and user. Listings arrive in batches
  like local ones and refresh after Fūin's own jobs change the folder. Copy, move, delete, rename, new folder, new
  file and undo between local folders and SFTP run in the native engine with progress, pause, cancel (no partial file
  left), the conflict dialog, permissions and modification times; reads and writes keep 16 requests in flight.
  Listing 50 000 files on a server on the same machine, connecting included, takes about 120 ms instead of about
  180 ms through KIO's sftp worker and `KCoreDirLister` (10 000: 45 ms instead of 63 ms; an empty folder: 27 ms
  instead of 40 ms). The preview downloads files up to 32 MiB into a temporary folder kept for the session, and
  counts the items of a remote folder ([#22](https://github.com/GalaStore/fuin/issues/22)).
- `smb://` through each OS: on Windows the share is connected with `WNetAddConnection2` (Windows asks for credentials
  when needed) and opened as `\\server\share`; on macOS NetFS mounts it under `/Volumes`, asking in its own dialog.
  Linux keeps KIO's smb worker, and gvfs mounts are local folders already. The Windows parts now compile in the Windows CI job ([#32](https://github.com/GalaStore/fuin/issues/32)); the macOS parts are written but not compiled yet. The path bar's placeholder shows each platform's examples
  ([#22](https://github.com/GalaStore/fuin/issues/22)).
- An own history for the *Recent* place in every build, replacing KIO's `recentlyused:/` (and with it the need for
  `plasma-activities-stats`): files opened and folders visited from Fūin are kept in `recent.json` next to
  `fuin.conf` (local paths only, the newest 200), merged with the OS's recent documents (`recently-used.xbel` on Linux,
  the *Recent* folder's shortcuts on Windows, Spotlight's last-used date over 30 days on macOS) and listed natively as
  `recent:/`, folders and files that no longer exist left out. Names the secret guard flags (`.env`, `id_rsa`, `*.pem`…)
  are never recorded nor listed. *Ajustes → Places* can turn the history off (nothing is recorded or listed and the
  place hides) and clear it. The Windows sources now compile in the Windows CI job ([#32](https://github.com/GalaStore/fuin/issues/32)); the macOS sources are written but not compiled yet
  ([#23](https://github.com/GalaStore/fuin/issues/23)).
- Drives in the sidebar come from each OS in every build instead of Solid, which Fūin no longer uses directly (KIO
  builds still pull it in through KIO). On Linux UDisks2 over D-Bus lists every file system, mounted or not, shows a
  plugged-in, removed or automounted drive within about 150 ms, and mounts and ejects as the user with polkit
  deciding, never as root; ejecting unmounts, then ejects removable media or powers off a USB disk once nothing else on
  the drive is mounted. Mounted network shares (NFS, SMB, SSHFS…) are listed from `QStorageInfo`, as is everything when
  UDisks2 is not running. On Windows each drive letter is a drive, `WM_DEVICECHANGE` shows plugging in and out and the
  shell's *Eject* verb ejects; on macOS DiskArbitration reports disks coming and going and unmounts and ejects them as
  Finder does. Free-space bars, places and bookmarks (kept in `fuin.conf`) are unchanged. `tst_volumes` covers
  listing, hot-plugging, mounting and ejecting against a fake UDisks2 on the test's private bus. The Windows sources now compile in the Windows CI job ([#32](https://github.com/GalaStore/fuin/issues/32)); the macOS sources are written but not compiled yet ([#24](https://github.com/GalaStore/fuin/issues/24)).
- Default applications and *Open with* from each OS in every build instead of KService and `KApplicationTrader`,
  which Fūin no longer uses directly (KIO builds still pull KService in through KIO). On Linux Fūin reads the XDG MIME
  applications spec itself: the `.desktop` files in `$XDG_DATA_HOME/applications` and each `$XDG_DATA_DIRS/applications`
  (an id higher up hides the same id further down, `Hidden` and a missing `TryExec` hide an application), and every
  `mimeapps.list` in the spec's order, `$desktop-mimeapps.list` for each `XDG_CURRENT_DESKTOP` first, from
  `$XDG_CONFIG_HOME` and `$XDG_CONFIG_DIRS` down to the application folders, with added and removed associations,
  aliases and parent types. Choosing a default in *Ajustes* writes `[Default Applications]` and moves the application
  to the front of `[Added Associations]` in `$XDG_CONFIG_HOME/mimeapps.list`, keeping every other line and a
  symlinked file, so GLib (`gio mime`), xdg-utils and KDE see the same default. Installed or removed applications
  show up within a second. *Open with* runs the application's `Exec` line itself (field codes, quoting, `Terminal=`
  applications through the configured terminal); applications that take URLs get remote files as they are and the
  others get a local copy, downloaded through `RemoteFs` for `sftp://`. On Windows the handlers come from
  `SHAssocEnumHandlers` and open the files through `IAssocHandler::Invoke`; Windows lets only the user change a
  default, so choosing one opens the system's *Open with* dialog, as *Ajustes* explains. On macOS LaunchServices lists,
  opens with and sets the default by UTI. `tst_defaultapps` covers the lookup order, writing defaults, added and
  removed associations, listing and launching against fake `.desktop` files in a temporary `HOME`. The Windows sources now compile in the Windows CI job ([#32](https://github.com/GalaStore/fuin/issues/32)); the macOS sources are written but not compiled yet ([#25](https://github.com/GalaStore/fuin/issues/25)).
- Thumbnails are made natively in every build instead of by KIO's thumbnailers. On Linux Fūin follows the
  freedesktop.org thumbnail managing standard: thumbnails go to `$XDG_CACHE_HOME/thumbnails/{normal,large,x-large,
  xx-large}` named after the MD5 of the file's URI, with `Thumb::URI` and `Thumb::MTime`, written atomically and
  private (0600 files, 0700 folders), so they are reused after a restart and shared with Nautilus, Dolphin and other
  file managers both ways; a changed file gets a new one, and files that cannot be thumbnailed are recorded under
  `fail/fuin-<version>` and not tried again until they change. Images are decoded by Qt at the thumbnail's size
  (JPEG decodes scaled down directly, EXIF orientation applied); videos, PDFs and formats Qt cannot read go to the
  thumbnailers installed in `$XDG_DATA_DIRS/thumbnailers` (`ffmpegthumbnailer`, `evince`, `glycin`…), found again
  when one is installed or removed. Windows uses `IShellItemImageFactory` (Explorer's handlers and thumbnail cache)
  and macOS `QLThumbnailGenerator`, both falling back to Qt for images. Thumbnails are made on a bounded pool of
  workers, newest request first, so what is in view comes before what was scrolled past, and requests for items
  scrolled away are dropped before they start. Items in the trash are thumbnailed from their file and `sftp://`
  files up to 16 MiB from a temporary copy. `bench_thumbnails` flings through 5 000 photos of 1024×768: the UI thread
  spends at most 2 ms a frame on thumbnails, the last screen is ready 16 ms after the fling stops (240 ms on two
  cores, where making all 5 000 takes 13 s), and all 5 000 come from the disk cache in 220 ms. The Windows sources now compile in the Windows CI job ([#32](https://github.com/GalaStore/fuin/issues/32)); the macOS sources are written but not compiled yet ([#26](https://github.com/GalaStore/fuin/issues/26)).
- Windows paths and file names: `C:\`, other drives and `\\server\share` are roots in the breadcrumbs, *Up*, tab
  titles and the path bar (typing `D:` opens the drive's root), and paths in the UI use the OS's separators. The native
  lister, watcher and file engine use `\\?\` paths on Windows, so folders past 260 characters work, and the
  executable is long path aware. Names are checked with the rules of the running OS before creating or renaming: on
  Windows also `\ : * ? " < > |`, control characters, a trailing dot or space and reserved names (`CON`, `PRN`, `AUX`,
  `NUL`, `COM1`–`COM9`, `LPT1`–`LPT9`, also with an extension). The rules live in `src/platform/Paths.cpp` as pure
  string logic, and `tst_paths` checks the POSIX and the Windows rules on every OS. The Windows parts now compile in the Windows CI job ([#27](https://github.com/GalaStore/fuin/issues/27), [#32](https://github.com/GalaStore/fuin/issues/32)).

- `bench_startup` (label `bench`) times `fuin --version` and `fuin --mcp`, counts the libraries `fuin` links, and opens
  the GUI offscreen on a small folder with `HOME` and the XDG folders in a temporary folder: time to the first frame
  and RSS and mapped libraries once idle. It fails when `--version` takes 10 ms or 15 MiB or more, or the first frame
  80 ms or more ([#30](https://github.com/GalaStore/fuin/issues/30)).
- A Windows CI job (`windows-latest`, MSVC, Qt 6.12, `FUIN_WITH_KIO=OFF`, warnings as errors) builds `fuin.exe` and
  `fuin-gui.exe`, runs the tests (`tst_dirlister` and `tst_filejobs` stay POSIX-only for now), checks that `fuin.exe`
  is a console program and that both carry the UTF-8 manifest, deploys them with `windeployqt`, the MSVC runtime,
  libssh, OpenSSL and DuckDB into one folder, starts the GUI from it with only `System32` on `PATH`, and uploads it as
  the `fuin-windows-x64` artifact. `.github/scripts/windows-deps.ps1` builds libssh 0.12.2 against OpenSSL 3.5.10 and
  fetches DuckDB 2.0.1, each pinned by SHA-256. The GUI now builds without KIO on Windows: the clipboard goes through
  Qt with the cut marks of KDE and Explorer, and files open through the shell. Compiling the Windows code for the
  first time fixed file times on copy, paths like `C:/…` being read as URLs with the scheme `c` when selecting, and
  the first field of the GGUF and ONNX previews ([#32](https://github.com/GalaStore/fuin/issues/32)).
- The smoke tests no longer pack nothing when the build folder sits in a git checkout that ignores it.

### Changed

- Start-up: `fuin` is now a small command line that links Qt Core only. It answers `--version`, `--mcp` and
  `--context` itself and replaces itself with the GUI, `fuin-gui`, for everything else, so `fuin --version` maps 22
  libraries instead of 123 and takes 1.7 ms and 11 MiB instead of 31 ms and 96 MiB (`--mcp` answering initialize:
  1.8 ms and 13 MiB instead of 21 ms and 89 MiB). `fuin-gui` is installed to `libexec/fuin/`; packagers must install
  both, and `fuin` finds it there or next to itself in a build tree. `FUIN_WITH_KIO=OFF` now builds `fuin` too. The
  MCP server talks to a running window over a plain Unix socket instead of QtNetwork, and the preview reads image
  sizes (PNG, JPEG, GIF, BMP, WebP) from the file header instead of through Qt's image plugins. The QML is compiled
  ahead of time in a QML module, and the settings, the simple dialogs and the columns view are built on first use.
  The window icon is set after the first frame, and the clipboard count uses the icon font instead of `⧉` and `✂`,
  which made fontconfig search every font. Opening a folder offscreen on the reference machine (Ryzen 7 9800X3D),
  the first frame comes after 138 ms instead of 154 ms, and the idle window uses 122 MiB instead of 128 MiB (with the
  NVIDIA GLX library forced through `__GLX_VENDOR_LIBRARY_NAME`: 151 ms instead of 164 ms, 162 MiB instead of
  166 MiB). The 80 ms first frame target is not met yet ([#30](https://github.com/GalaStore/fuin/issues/30)).
- Windows: `fuin.exe` is the console command for `--mcp` and `--context`, and the GUI is `fuin-gui.exe`, a
  GUI-subsystem program installed next to it (where the Qt DLLs are) that `fuin.exe` starts for everything else.
  stdin and stdout are binary (no CRLF translation, no Ctrl+Z end of file), the console shows UTF-8 while `fuin`
  runs, and both executables ask for UTF-8 as their code page (Windows 10 1903 on), so non-ASCII file names
  round-trip through MCP and `--context`. The settings' MCP snippets name `fuin.exe`, not the GUI. The smoke tests
  check names with accents, CJK and an emoji on every OS. The Windows parts now compile in the Windows CI job ([#31](https://github.com/GalaStore/fuin/issues/31), [#32](https://github.com/GalaStore/fuin/issues/32)).
- KIO, KService and Solid are no longer used outside `src/platform/kio/`: `FolderModel`, `FileOps`, `PlacesModel`,
  the default apps page and the thumbnail provider go through the platform interfaces. Behaviour is unchanged
  ([#16](https://github.com/GalaStore/fuin/issues/16)).
- `FolderModel` no longer holds `KFileItem`s: it stores a compact own `FileEntry` (URL, name, size, modification time,
  directory/hidden/link flags and a MIME type guessed from the name on first use), about 440 heap bytes per entry
  instead of about 1 080. The KIO backend converts what it lists; search results still sniff the content when the name
  is not enough ([#17](https://github.com/GalaStore/fuin/issues/17)).
- More tests run in the `FUIN_WITH_KIO=OFF` build, which still has no app until the native backends land.
- Local folders are listed natively on a worker thread: `getdents64` with a large buffer and one `statx` per entry
  (type, size and mtime only, `AT_STATX_DONT_SYNC`) on Linux. Results reach `FolderModel` in batches, opening another
  folder cancels the running listing, and refreshing reports the difference against the last listing. Populating the
  model with 100 000 folders takes about 230 ms instead of about 500 ms (10 000: 21 ms instead of 30 ms; 50 000: 111 ms
  instead of 190 ms; Arch, warm cache, `bench_foldermodel`). KIO still lists non-local URLs (`trash:/`, `sftp:`,
  `recentlyused:/`) ([#18](https://github.com/GalaStore/fuin/issues/18)).
- The Windows lister (`FindFirstFileExW`) now compiles in the Windows CI job ([#32](https://github.com/GalaStore/fuin/issues/32)) and is covered indirectly through `tst_foldermodel` (`tst_dirlister` stays POSIX-only). The macOS lister (`getattrlistbulk`) is written but not compiled yet.
- The open local folder is watched natively in every build (inotify on Linux) instead of through `KDirWatch`.
  Changes from other programs are applied one by one (additions, deletions, updates, and renames that keep the item
  and its selection) instead of relisting the folder, and a burst is gathered into one check every 100 ms. With a file
  appended to nonstop in a 50 000-entry folder, Fūin uses about 0.2% of a core instead of about 18% (21 full relists
  in 10 s), and a change shows after about 110 ms instead of about 700 ms. Lost events fall back to a relist, and a
  watched folder that is deleted or moved empties and reports an error. On Linux every watched folder shares one
  inotify instance, so many tabs stay under the per-user instance limit; when the system runs out of inotify watches,
  a folder shows changes only when refreshed and takes a watch again once one is free. The Windows watcher
  (`ReadDirectoryChangesW`) now compiles in the Windows CI job ([#32](https://github.com/GalaStore/fuin/issues/32)); the macOS watcher (FSEvents) is written but not compiled yet
  ([#19](https://github.com/GalaStore/fuin/issues/19)).
- The sidebar watches the folders that hold its places (standard folders, projects and extra places): a place folder
  that is created, deleted or renamed shows or hides at once instead of on the next 30-second refresh
  ([#19](https://github.com/GalaStore/fuin/issues/19)).
- Copy, move, delete, new folder, new file and rename of local files run in an own engine on a worker thread instead
  of KIO jobs, with progress by bytes and items, speed, time left, pause and cancel. Files are cloned where the file
  system can (`FICLONE` on btrfs/XFS: a 1 GiB copy takes under 1 ms) and copied in the kernel with `copy_file_range`
  otherwise, keeping permissions, times and extended attributes. Copying 10 000 small files takes about 43 ms instead
  of about 270 ms with KIO (`cp -r`: 35 ms) on tmpfs and 94 ms instead of 326 ms (`cp -r`: 75 ms) on btrfs; moving
  them to another file system takes 180 ms instead of 700 ms (`mv`: 126 ms). A move inside a volume is a rename that
  never replaces an existing item; across volumes the source is deleted only after everything is copied. Canceling
  removes the file being written. KIO still runs the jobs that involve non-local URLs and the trash
  ([#20](https://github.com/GalaStore/fuin/issues/20)).
- When an item already exists at the destination of a local copy or move, a dialog shows the size and date of both
  and offers Replace (Merge for two folders), Keep both (a free "name (1).ext"), Skip or Cancel, optionally for the
  rest of the job ([#20](https://github.com/GalaStore/fuin/issues/20)).
- Undo has its own history instead of `KIO::FileUndoManager`: copy (the copies go to the trash), move, rename, new
  folder (while empty), new file and move to the trash ([#20](https://github.com/GalaStore/fuin/issues/20)).
- The Windows copy primitives (`CopyFileExW`, `MoveFileExW`) now compile in the Windows CI job ([#32](https://github.com/GalaStore/fuin/issues/32)) (`tst_filejobs` stays POSIX-only). The macOS primitives (`copyfile` with `COPYFILE_CLONE`, `renamex_np`) are written but not compiled yet.
- `tst_dirlister` covers the native lister (hidden files, symlinks and broken links, refresh diffs, cancellation, errors,
  watching), and `tst_foldermodel` and the listing benchmark now build in `FUIN_WITH_KIO=OFF` builds as well.
- Moving local items to the trash no longer goes through KIO: `QFile::moveToTrash` puts them in the system trash
  (the freedesktop.org trash on Linux: `$XDG_DATA_HOME/Trash`, or `$topdir/.Trash-$uid` on other volumes), and undo
  puts them back through the native engine, asking when something now takes their place and recreating a folder that
  is gone. Without KIO the trash is also listed, restored and emptied natively: every trash folder on the mounted
  volumes, the original location and deletion date from each `.trashinfo`, records and `directorysizes` entries
  dropped on restore, so items trashed by other file managers show up and the other way round. KIO builds still
  list, restore and empty `trash:/` through KIO, and its listings refresh after a native trash
  ([#21](https://github.com/GalaStore/fuin/issues/21)).
- The trash view shows the deletion date and the original folder instead of the modification date and the type, and
  sorts by the deletion date ([#21](https://github.com/GalaStore/fuin/issues/21)).
- The Windows Recycle Bin (each drive's `$Recycle.Bin\<SID>`, read from its `$I` records) now compiles in the Windows CI job ([#32](https://github.com/GalaStore/fuin/issues/32)). The macOS trash (`~/.Trash` and each volume's `.Trashes/<uid>`, with the Finder "Put Back" location from `.DS_Store`) is written but not compiled yet.
- Parquet previews no longer use Apache Arrow: an own reader decodes the file's footer (Thrift compact protocol) for
  the schema with nested and logical types, row count, row groups, compression codecs and exact column statistics.
  Columns of nested files that hold a single value column (such as a list of numbers) now get statistics too, and
  the compression field lists every codec in the file. Files are treated as untrusted: every read is bounds-checked
  and sizes, counts and nesting are capped, so a damaged footer shows an error. Fūin builds and runs without Arrow
  ([#28](https://github.com/GalaStore/fuin/issues/28)).
- The first rows of a Parquet file come from DuckDB's C API, loaded at run time (`libduckdb`, or the library named by
  `FUIN_DUCKDB_LIBRARY`) only when the *Data* tab is opened, or when an MCP `fuin_inspect` call or a context pack
  asks for sample rows. Without DuckDB the schema and statistics still show, with a note on how to get the rows.
  Fūin does not link DuckDB; *Open in DuckDB* still uses the `duckdb` command, and CSV and JSON previews keep their
  own parsers ([#28](https://github.com/GalaStore/fuin/issues/28)).
- Recursive search runs in process instead of starting `fd` and `rg` (or `find` and `grep` when they were missing):
  folders are listed through the native listers on a pool of threads that steal folders and files from each other.
  It skips what fd and ripgrep skipped: hidden entries unless they are shown, `.git`, and the rules of `.gitignore`
  inside a git repository, `.git/info/exclude`, the global git excludes file, `.ignore` and `.fdignore` (names) or
  `.rgignore` (content), from the searched folder and the folders above it. Symbolic links are listed but never
  followed or read, and content search skips binary files. Results stream into the view as before and a newer query
  cancels the running one; a query with `*` or `?` matches names as a glob. MCP `fuin_search` returns the same
  results as with fd and ripgrep, now sorted by path, still without secret files, and gains `match` (`substring`,
  `glob` or `fuzzy`) and `regex` (content as a regular expression, through `QRegularExpression`); `truncated` now
  tells when the results were cut at the limit. On a warm generated corpus, searching 100 000 file names takes
  9.5 ms instead of 10.2 ms with fd, and the content of 20 000 files of 8 KiB 9.0 ms instead of 9.2 ms with ripgrep
  (a regular expression: 12.7 ms instead of 9.5 ms) ([#29](https://github.com/GalaStore/fuin/issues/29)).

### Removed

- The `FUIN_WITH_PARQUET` CMake option and the Apache Arrow dependency; CI no longer builds a configuration without
  Parquet ([#28](https://github.com/GalaStore/fuin/issues/28)).
- Fūin no longer needs `fd` or `ripgrep` ([#29](https://github.com/GalaStore/fuin/issues/29)).

## [0.3.1] - 2026-11-26

### Added

- The icon font is bundled: `assets/fonts/FuinIcons.ttf` is a 94 KB subset of Material Symbols Rounded (© Google,
  Apache-2.0) with the icons Fūin uses, regenerated by `tools/subset-icons.sh`. Fūin no longer needs the
  `ttf-material-symbols-variable` font installed, and `tst_icons` checks that every icon used in the QML is in the
  subset ([#15](https://github.com/GalaStore/fuin/issues/15)).
- File types without a theme icon get a fallback glyph that matches their category (image, video, audio, PDF, archive,
  text…) instead of a generic one.

### Fixed

- Drag and drop works again: dragging files onto a folder, the sidebar or a path bar crumb moves or copies them. The pane was
  the drag source and Qt ignores drops whose source contains the drop area, so no folder ever accepted a drop; each file
  now has its own drag proxy as the source, and `tst_dragdrop` covers it
  ([#57](https://github.com/GalaStore/fuin/issues/57)).

### Changed

- The *CLI* button of the AI panel copies `fuin --context <paths>` without `| wl-copy`, so it no longer depends on a
  Wayland clipboard tool; pipe it to your own clipboard command if you want it on the clipboard.
- Sizes below 1 KiB are shown as `1023 B` (not `1,023 B`) and larger ones through Qt's locale formatting instead of KIO.
- The git branch and dirty count of a folder are read with plain `git` calls instead of through `sh`.
- Terminal launching moved to a per-OS launcher (`src/platform/Terminal.cpp`); commands such as the DuckDB shell are
  passed to the terminal as arguments instead of through `sh -c`.
- Part of the v1.0 portability work ([#15](https://github.com/GalaStore/fuin/issues/15)): MSVC gets `/W4` instead of the
  GCC/Clang warning flags, the desktop file, icon and metainfo are installed on Linux only, and the IPC endpoint is a
  named pipe (`fuin-<user>`) on Windows.

## [0.3.0] - 2026-11-21

### Added

- Unit tests for the preview parsers (`tst_inspector`: CSV/TSV, JSON, JSON Lines, safetensors, GGUF v2/v3, ONNX and,
  with Arrow, Parquet) and for the secret guard (`tst_secretguard`: every file name and token pattern, positive and
  negative). CI runs them with and without Parquet ([#7](https://github.com/GalaStore/fuin/issues/7)).
- *Ajustes* has *General*, *Places*, *Appearance* and *Agents (MCP)* sections for every documented `fuin.conf`
  key: terminal and editor (showing the auto-detected default), project folders and extra places, animations and
  speed, the colours and shell settings files, and the MCP roots and write permission. Changes apply without a
  restart ([#8](https://github.com/GalaStore/fuin/issues/8)).
- Spanish translation for the file chooser (portal) strings.

### Fixed

- `fuin --portal` no longer delays login by about 25 s. Qt's start-up called the portal (app ID registration and
  portal-aware platform themes such as qt6ct), which was itself waiting for Fūin, so both hung until D-Bus activation
  timed out. Portal mode now keeps Qt away from the portal, takes its bus name before loading the picker (built on
  the first request) and reads the qt6ct icons, style, font and palette itself
  ([#39](https://github.com/GalaStore/fuin/issues/39)).

## [0.2.0] - 2026-11-19

### Added

- `CHANGELOG.md` ([#5](https://github.com/GalaStore/fuin/issues/5)).
- `ROADMAP.md`, linked from the READMEs.
- GitHub issue forms, a pull request template and a security policy (`SECURITY.md`).
- `FUIN_BUILD_TESTS` CMake option: `tst_foldermodel` (QTest with a fatal `QAbstractItemModelTester`) and the
  `bench_foldermodel` listing benchmark. CI runs the tests on both Parquet configurations
  ([#38](https://github.com/GalaStore/fuin/pull/38)).
- CTest smoke tests for the command line: `fuin --version`, `--context` in Markdown and XML (a fixture `.env` stays
  out of the pack) and the MCP server (initialize, the 11 `fuin_*` tools, `fuin_read_file` refusing a secret). They
  run headless and replace the inline smoke step in CI ([#3](https://github.com/GalaStore/fuin/issues/3)).
- Translations: the UI uses English source text with `qsTr()` / `tr()` and ships a Spanish translation
  (`i18n/fuin_es.ts`) built with `qt_add_translations()`. Fūin follows the system locale and falls back to English;
  building now needs `qt6-tools` ([#2](https://github.com/GalaStore/fuin/issues/2)).
- System file chooser: `fuin --portal` implements the xdg-desktop-portal FileChooser backend in Fūin windows (open
  files or a folder, save with overwrite confirmation, save several files, filters). D-Bus starts it on demand and it
  exits when idle. The install adds `fuin.portal` and a D-Bus service file (CMake option `FUIN_WITH_PORTAL`, `ON` on
  Linux); select it with `org.freedesktop.impl.portal.FileChooser=fuin` in `portals.conf`
  ([#39](https://github.com/GalaStore/fuin/issues/39)).
- GitHub Releases: pushing a `v*` tag builds and tests on Arch Linux and publishes the release with the version's
  `CHANGELOG.md` section as notes (`.github/scripts/release-notes.sh`). The release checklist is in
  `CONTRIBUTING.md` ([#6](https://github.com/GalaStore/fuin/issues/6)).

### Changed

- `fuin --mcp` and `fuin --context` output is always English: MCP tool titles, approval titles, inspector fields,
  context pack headings and the `--context` summary line. Tool names and descriptions are unchanged
  ([#2](https://github.com/GalaStore/fuin/issues/2)).
- The PKGBUILD pins the sha256 of the v0.1.0 source tarball and comes with a generated `.SRCINFO`.

### Fixed

- Listing large folders is no longer quadratic: KIO batches are merged into the sorted view instead of resetting
  the model and re-sorting every item, so 100 000 files list in well under a second (about 0.6 s in the full GUI,
  down from about 52 s). Large refreshes and deletions are linear, and the selection and current item survive the
  listing ([#10](https://github.com/GalaStore/fuin/issues/10), [#38](https://github.com/GalaStore/fuin/pull/38)).

## [0.1.0] - 2026-10-20

First public release.

### Added

- Files: tabs, split view (F3) with copy/move to the other pane (F5/F6), and grid, list and column views.
- Editable path bar (Ctrl+L) with completion and any KIO URL (`sftp://`, `smb://`, `mtp:/`, `trash:/`…).
- Sidebar with places, removable drives (Solid, with usage bars and mount/eject), network and trash; thumbnails,
  drag and drop and *Open with…*.
- Copy, move and trash with progress and undo (Ctrl+Z).
- Type-to-filter, recursive search with `fd`, and git badges (branch and changes).
- Default applications settings page (Ctrl+,): shows and changes the system's default application per file type,
  written to `~/.config/mimeapps.list`, with a context menu entry that opens it for the selected file's type.
- Previews: code with syntax highlighting, Markdown, images, video and PDF.
- Table inspector for CSV/TSV/JSON/JSONL/Parquet (schema, rows, nulls, min/max, *Copy SQL*, *Open in DuckDB*);
  Parquet support is optional (`FUIN_WITH_PARQUET`, Apache Arrow).
- Model inspector for safetensors, GGUF and ONNX (parameters, dtypes, quantization) without loading the weights.
- AI context packs (Ctrl+Shift+I or `fuin --context`): the selection or folder as one Markdown/XML pack, respecting
  `.gitignore`, with schemas instead of data for large tables and models, and a token estimate.
- MCP server (`fuin --mcp`) for coding agents. Writing is off by default; when enabled, every change asks for
  confirmation in the GUI and can be undone.
- Secret guard: `.env` files, keys and tokens are marked and never sent to an AI.
- Single-instance GUI with `--reveal` and `--preview`.
- Material 3 theme with optional live colours from matugen; XDG configuration under `$XDG_CONFIG_HOME/fuin`.
- Packaging: desktop entry, AppStream metadata, icons and a PKGBUILD in `packaging/`, with optional
  `plasma-activities-stats` for the Recent place.
- GitHub Actions CI on Arch Linux, with and without Parquet, including headless smoke tests.
- README (English and Spanish), contributing guide and design notes.

### Fixed

- Opening applications that run in a terminal (such as `vim` for text files) outside Plasma: when KIO has no usable
  terminal configured, Fūin provides the terminal it resolves (preferring `xdg-terminal-exec`) through its own
  `~/.config/fuinrc`, never `kdeglobals`. The error toast names the file and the application.

[Unreleased]: https://github.com/GalaStore/fuin/compare/v0.3.1...HEAD
[0.3.1]: https://github.com/GalaStore/fuin/compare/v0.3.0...v0.3.1
[0.3.0]: https://github.com/GalaStore/fuin/compare/v0.2.0...v0.3.0
[0.2.0]: https://github.com/GalaStore/fuin/compare/v0.1.0...v0.2.0
[0.1.0]: https://github.com/GalaStore/fuin/releases/tag/v0.1.0
