# Fūin — design notes

## Goals

1. A file manager that is *faster to drive than Dolphin* for people who live in a terminal and an editor:
   keyboard first, instant filter, split panes, columns, good previews.
2. Never reinvent file system plumbing: local folders are listed, watched, copied and trashed by native backends; `sftp://`
   goes through libssh (`FUIN_WITH_SFTP`); drives come from UDisks2 on Linux (`QStorageInfo` for network shares and when
   UDisks2 is not running), drive letters on Windows and DiskArbitration on macOS; bookmarks stay in `fuin.conf`. Thumbnails are
   native (freedesktop.org cache on Linux, visible items first). **KIO** still serves the other remote protocols (and `trash:/` when `FUIN_WITH_KIO` is on). The app is "a new face on KIO"
   where those services are used. KIO sits behind the platform layer (`src/platform/`, `FUIN_WITH_KIO`), the seam where native
   backends plug in.
   The *Recent* place is Fūin's own history (`recent.json`, listed as `recent:/`), not KIO's `recentlyused:/`.
   *Open with* and default applications come from the XDG MIME spec on Linux, the shell on Windows and LaunchServices on macOS, not KService.
   Local path roots, breadcrumbs and valid names come from `src/platform/Paths.h` (pure string logic, POSIX or Windows style, so Linux can test both). Internal paths stay in Qt's `/` form; the UI shows native separators. On Windows, drive letters and UNC shares are roots, and the native lister and file engine use `\\?\` long paths (written, not compiled yet).
3. Make the file manager a useful **bridge between the user and AI tools**: the place where you pick context for a
   chat, and the thing agents can ask "what is the user looking at?".
4. Calm visuals: rounded cards, Material 3 colour roles, no dashed or stitched lines, motion that can be turned off.

## Architecture

```
            ┌───────────────── QML (qml/) ─────────────────┐
            │ AppWindow · TabPage · FolderPane · Sidebar   │
            │ PathBar · Preview · DataTable · AiPanel      │
            └──────┬──────────────┬───────────────┬────────┘
   FolderModel ────┘   FileOps ───┘   Previewer ──┘  ContextPack, Ipc, Theme, Config, Places
 (DirLister+watch)   (native jobs,       (QtConcurrent →
   git badges,        own undo,        Inspector)
   Search)            clipboard)
                                        Inspector ── Parquet footer, safetensors, GGUF, ONNX, CSV/JSON
 McpServer (stdio, headless) ──IPC socket──► IpcServer (GUI): state, reveal, confirmations
```

- **Two executables.** `fuin` is a Qt-Core-only command line (`fuin_core`) that answers `--version`, `--mcp` and `--context` itself and starts `fuin-gui` for everything else, including `--portal`. On Linux it hands over with `execv` and `fuin-gui` installs to `libexec/fuin/` (or sits next to `fuin` in a build tree). On Windows, `fuin.exe` is the console program (binary UTF-8 stdin/stdout, UTF-8 console and manifest code page) and starts `fuin-gui.exe` with `QProcess::startDetached`; `fuin-gui.exe` is a GUI-subsystem program installed next to `fuin.exe`, where the Qt DLLs are. A Windows CI job (MSVC, Qt 6.12, `FUIN_WITH_KIO=OFF`) builds both, with warnings as errors. On Windows, `fuin-gui` builds without KIO: a Qt clipboard backend (KDE cut marker and Explorer's Preferred DropEffect) and `Launcher::open` through `ShellExecuteExW`. Linux and macOS without KIO still stop before the GUI, because they have no `Launcher::open`. `fuin` passes its own path as argv[0], so the GUI still looks like `fuin`. The desktop file and the portal service still start `fuin`. The QML is compiled ahead of time (`qt_add_qml_module`); settings, simple dialogs and the columns view are built on first use. `bench_startup` tracks `--version`, `--mcp`, linked libraries and time to the first frame (the 80 ms first-frame target is not met yet).
- **One GUI process per user session.** The GUI listens on `$XDG_RUNTIME_DIR/fuin.sock` (user-only). A second
  `fuin …` forwards its request (open / reveal / preview) and exits.
- **`fuin --mcp`** is a separate headless process started by the agent (no Qt Quick or KDE libraries). Read-only tools work even when the GUI
  is closed (they use the same `Inspector` and `ContextPacker` code). `fuin_get_current_view` and all write
  tools talk to the GUI over a plain Unix socket; writes are executed *by the GUI* through `FileOps`, so they show progress
  and land in the same undo history as the user's own actions.
- **Theme** exposes 30 Material 3 roles as properties. It reads an optional matugen-style JSON (path configurable),
  watches the file and its directory (atomic renames), and cross-fades colours over 600 ms.
- **Search** (`src/fs/Search.cpp`) walks folders in process through the native listers, on a pool of threads that steal folders and files from each other, and skips what fd and ripgrep skip (hidden entries, `.git`, ignore files). Names match as a substring, glob or fuzzy; content search is a literal or a regular expression (`QRegularExpression`), skipping binary files. Results stream in and a newer query cancels the running one. `FolderModel` and MCP `fuin_search` share the same engine; neither starts `fd` or `rg`.
- **Parquet previews** read the file footer in house (Thrift compact `FileMetaData`: schema, row groups, codecs, exact column statistics). First rows come from DuckDB's C API, loaded at run time only when asked (`libduckdb` or `FUIN_DUCKDB_LIBRARY`); without DuckDB the metadata still shows. Fūin does not link Arrow or DuckDB, so it no longer needs a rebuild when Arch bumps Arrow's soname. The `FUIN_WITH_PARQUET` option is gone.

## AI features — evaluated

| Idea | Value | Cost / risk | Decision |
|---|---|---|---|
| **Context pack** (selection → Markdown/XML, tree + files, token estimate) | Very high: the most common "AI + files" chore | Low | ✅ shipped (GUI, CLI, MCP) |
| **MCP server** (current view, list/read/search/inspect, reveal; confirmed writes) | High: agents stop guessing paths, user sees what agents touch | Medium: security | ✅ shipped, read-only by default, roots sandbox, GUI confirmation + undo |
| **Data-engineer previews** (Parquet/CSV/JSONL schema + stats, DuckDB SQL/open) | High for data work; also feeds context packs with schemas instead of raw data | Low–medium | ✅ shipped |
| **ML model inspector** (safetensors/GGUF/ONNX headers; HF cache & Ollama places) | Medium–high: "what is this 8 GB file?" | Low (header parsing only) | ✅ shipped |
| **Secret guard** (.env/keys/tokens badges; never sent to AI) | High as a safety net for the two features above | Low | ✅ shipped |
| **Ask your files** (semantic search, local embeddings) | High, but only once indexed | High: indexing, storage, battery | 🧪 designed below, flag off |
| Smart rename / organise with an LLM | Medium | Needs a model + careful UX | ❌ later, via MCP agents instead |
| Auto-tagging images with a VLM | Low–medium | Heavy | ❌ |
| Chat panel inside the file manager | Low: duplicates Claude/Cursor | Medium | ❌ — integrate with agents via MCP instead |

### Context pack rules

- Inputs: files and folders. Folders inside a git work tree use `git ls-files -co --exclude-standard`;
  otherwise a walker skips `node_modules`, `.venv`, `target`, `build`, `dist`, `__pycache__`, `.git`…
- Skipped: secret-looking names and contents, lockfiles, binaries, files > 256 KB, beyond 400 files / 2 MB.
- Parquet, safetensors, GGUF, ONNX and tables larger than 32 KB are included as a **schema summary**
  (columns, types, nulls, min/max, first rows / model header and tensors).
- Token estimate: characters / 3.6 (good enough for budgeting; shown before you paste).

### MCP security model

- Paths are canonicalised and must be inside `mcp/roots` (default `~`). Symlinks out of the roots are refused.
- `fuin_read_file` refuses binaries and anything the secret guard flags.
- Write tools are rejected unless `mcp/allowWrite=true` (toggle in the AI panel). Then each request opens a dialog
  in the GUI showing the client name and the exact operation; no answer in 120 s = rejected.
- Supports MCP protocol versions 2024-11-05 → 2025-11-25 (`initialize`) and the stateless 2026 draft
  (`server/discover`, per-result `ttlMs`/`cacheScope`).

## Semantic search ("Pregunta a tus ficheros") — design, disabled

- **Embeddings**: local Ollama (`ai/ollamaUrl`, default `http://127.0.0.1:11434`) with `nomic-embed-text`
  (768-d) — nothing leaves the machine. Detected at start-up; the card in the AI panel explains what is missing.
- **What gets indexed**: only folders the user opts in (per-folder toggle), text-like files ≤ 256 KB, respecting
  `.gitignore` and the secret guard. Data/model files are indexed through their schema summary.
- **Chunking**: ~1 200 characters with 200 overlap, split on headings / blank lines / function boundaries.
- **Storage**: `$XDG_CACHE_HOME/fuin/index.sqlite` — tables `files(path, mtime, size, hash)` and
  `chunks(file_id, ord, text, vec BLOB)`; vectors stored as float16; brute-force cosine search in a worker thread
  (fine up to ~200 k chunks), sqlite-vec later if needed.
- **Freshness**: `KDirWatch` on opted-in folders + mtime/hash check on start; indexing at idle priority, paused on
  battery.
- **UI**: query box → ranked files with the best-matching snippet; Enter reveals the file; "Add to context" button.
- **MCP**: `fuin_semantic_search(query, k)` with the same results.
- Why it is off: needs Ollama and an index, and the indexing UX (opt-in, progress, disk use) deserves its own
  release.

## Sample data for screenshots/tests

```sh
mkdir -p /tmp/fuin-demo && cd /tmp/fuin-demo
python3 - <<'PY'
import pyarrow as pa, pyarrow.parquet as pq, random, datetime
n = 5000
pq.write_table(pa.table({
    "order_id": range(100000, 100000 + n),
    "order_date": [datetime.date(2026, 1, 1) + datetime.timedelta(days=random.randint(0, 280)) for _ in range(n)],
    "city": [random.choice(["Madrid", "Barcelona", "Valencia"]) for _ in range(n)],
    "amount_eur": [round(random.uniform(5, 450), 2) for _ in range(n)],
}), "ventas_2026.parquet", compression="zstd")
PY
```
