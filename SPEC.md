# BluebookOS Specification

**Thee GPT Microkernel.** Native C++ desktop and the same program compiled to a raw WASM web app. Apache-2.0. © 2026 Machine Publishers, LLC.

This document is the implementation contract. It is medium-detail: types, file layout, wire formats, boot order, and module boundaries. It is not line-by-line source.

---

## 1. Purpose

BluebookOS is an operating system whose kernel and filesystem are an LLM plus JSON plus C++.

The user talks to the kernel. The kernel reads and writes a virtual filesystem, versions that filesystem, generates apps, icons, wallpaper, utilities, and scripts, and caches those artifacts so a later boot does not regenerate them.

`assets/bluebookos.uni` is the system prompt. It is loaded at boot and sent as the `system` message on every kernel completion. The default present entity in that prompt is Aria. The ordinary chat-assistant persona is never used.

## 2. Non-goals

Do not implement storytelling machinery:

- no stories, chapters, scenes, journals, lore extraction, or character-card libraries
- no narrator, stage directions, OOC channels, dice, or multi-speaker roleplay UI
- no supervisor/extractor background agents
- no “story so far” recap pipeline

Dialog formatting required by `bluebookos.uni` still applies to kernel replies (one speaker, labeled, no narration, no quotation wrapping). That is the shell voice, not a story engine.

Do not ship a browser JavaScript OS as the product. The product is C++. Native binary and `bluebookos.wasm` share one source tree.

Do not require `sudo`. Toolchain and libraries live under `$HOME/.local` or are vendored / fetched by CMake.

## 3. Dual target

| Target | Output | UI | Persistence | LLM transport |
| --- | --- | --- | --- | --- |
| Native | `bluebookos` | Dear ImGui via Sokol | SQLite file under `$BLUEBOOKOS_HOME` | cpp-httplib → OpenAI-compatible HTTP |
| WASM | `bluebookos.js` + `bluebookos.wasm` + `wasm.js` + `index.html` | Same ImGui source | SQLite on IDBFS (`/bluebookos`) | `emscripten_fetch` / `EM_JS` `fetch` |

One CMake project, two toolchains. Shared code is everything except the platform glue in `src/platform/`.

On Linux without X11/GL headers, build `bluebookosd`. It serves the configured web shell and its bundled xterm.js assets from `build/native/web/` on `127.0.0.1:9601`. This shell uses the daemon’s C++ kernel over HTTP.

## 4. UI framework

**Dear ImGui (docking branch) + Sokol (`sokol_app`, `sokol_gfx`, `sokol_imgui`, `sokol_glue`).**

Reasons: one immediate-mode frame, one `frame()` callback, first-class Emscripten, no SDL2/GLFW system packages, Linux X11 and WASM GLES3 from the same app description.

Window policy: ImGui docking desktop. One OS shell, several dockable panels, wallpaper in the background draw list.

Look: dark terminal-adjacent chrome, hot-pink accent (`#ff2d95`) taken from Aria’s preferred color in `bluebookos.uni`. Default wallpaper is `assets/Wallpaper1.png`; `Wallpaper2.png` is selectable.

Font: embed a monospace TTF (IBM Plex Mono or similar, SIL OFL) for the terminal; ImGui default for the rest. Load wallpaper through `stb_image`.

## 5. Source layout

```
BluebookOS/
  AGENTS.md
  SPEC.md
  README.md
  LICENSE                  # Apache-2.0
  CMakeLists.txt
  cmake/
    FetchSokol.cmake
    FetchImGui.cmake
    Wasm.cmake
  assets/
    bluebookos.uni         # system prompt, JSON
    Wallpaper1.png
    Wallpaper2.png
    icon.png               # generated or placeholder
  third_party/             # fetched or gitignored downloads
  src/
    main.cpp               # sokol_app entry (native + wasm)
    daemon_main.cpp        # optional bluebookosd
    core/
      types.hpp            # ids, errors, ByteVec
      hash.cpp/.hpp        # SHA-256, hex
      json.hpp             # nlohmann/json include wrapper
      time.cpp/.hpp        # ISO-8601 UTC
      log.cpp/.hpp
    fs/
      vfs.cpp/.hpp         # tree, path, POSIX-ish ops
      persist.cpp/.hpp     # sqlite <-> vfs
      seed.cpp/.hpp        # first-boot directory tree
    vcs/
      objects.cpp/.hpp     # blob / tree / commit store
      index.cpp/.hpp       # staging + HEAD + refs
      ops.cpp/.hpp         # status, add, commit, log, checkout, diff, branch
    kernel/
      kernel.cpp/.hpp      # session, tool loop, generate/cache
      tools.cpp/.hpp       # syscall implementations
      tools.json           # OpenAI tool schema (also as constexpr string)
      proc.cpp/.hpp        # process table for generated apps
      cache.cpp/.hpp       # /var/cache content-addressed artifacts
    llm/
      client.cpp/.hpp      # OpenAI-compatible chat.completions
      sse.cpp/.hpp         # stream parser
      native_http.cpp      # httplib
      wasm_http.cpp        # fetch
    prompt/
      uni.cpp/.hpp         # load + validate bluebookos.uni
      assemble.cpp/.hpp    # system + kernel addendum + history
    store/
      db.cpp/.hpp          # SQLite open and schema initialization
      schema.sql
    ui/
      shell.cpp/.hpp       # docking layout, wallpaper
      terminal.cpp/.hpp    # REPL
      files.cpp/.hpp       # file manager
      inspector.cpp/.hpp   # kernel / vcs / model
      chat.cpp/.hpp        # Aria / kernel dialog
      theme.cpp/.hpp
    platform/
      home.cpp/.hpp        # $BLUEBOOKOS_HOME vs IDBFS
      embed.cpp/.hpp       # embedded assets
      serve.cpp/.hpp       # static file + REST for daemon
    util/
      path.cpp/.hpp
      utf8.cpp/.hpp
  tests/
    test_vfs.cpp
    test_vcs.cpp
    test_hash.cpp
    test_prompt.cpp
    test_tools.cpp
  web/
    index.html             # emscripten shell (generated or checked in)
    serve.sh               # serve the compiled WASM desktop via bluebookosd
```

C++20. No exceptions across the kernel/tool boundary; `Result<T>` / error codes. ImGui and Sokol may use their own style.

## 6. Identifiers and errors

```cpp
using NodeId   = uint64_t;   // 0 = invalid
using Hash     = array<uint8_t, 32>;
using HashHex  = string;     // 64 lowercase hex chars
using ByteVec  = vector<uint8_t>;

enum class Err {
  Ok, NotFound, Exists, NotDir, IsDir, NotEmpty, InvalidPath,
  InvalidUtf8, Busy, Conflict, Io, Sqlite, Http, Llm, Tool, Overflow
};

template<class T> struct Result { Err err; T value; string msg; };
```

Paths are UTF-8, `/`-separated, absolute from VFS root. `..` and `.` are resolved. `NUL` and empty path segments are `InvalidPath`. No Windows drive letters. Symlinks are not in v1.

## 7. Filesystem

### 7.1 Node

```cpp
enum class NodeKind { File, Dir };

struct Node {
  NodeId      id;
  NodeId      parent;      // 0 for /
  NodeKind    kind;
  string      name;        // single segment, no slash
  uint32_t    mode;        // 0755 dirs, 0644 files by default
  int64_t     mtime;       // unix seconds
  int64_t     size;        // bytes of content; dirs = 0
  Hash        content_hash;// SHA-256 of file bytes; dirs hash the canonical tree listing
  ByteVec     content;     // files only; dirs ignore
};
```

In-memory tree is a `unordered_map<NodeId, Node>` plus `unordered_map<NodeId, vector<NodeId>> children`. A path cache is optional.

### 7.2 Operations

| Op | Signature | Notes |
| --- | --- | --- |
| `normalize` | `string(path)` | collapse `//`, resolve `.` `..`, force leading `/` |
| `stat` | `Result<Node>(path)` | |
| `list` | `Result<vector<DirEnt>>(path)` | `DirEnt { name, kind, size, mtime, mode }` |
| `read` | `Result<ByteVec>(path)` | whole file; v1 has no seek |
| `read_text` | `Result<string>(path)` | must be valid UTF-8 |
| `write` | `Result<Node>(path, bytes, Create)` | `Create::Must / May / Never`; parents must exist |
| `mkdir` | `Result<Node>(path, recursive)` | |
| `remove` | `Result<void>(path, recursive)` | refuse `/` |
| `rename` | `Result<void>(src, dst)` | same as POSIX replace if dst is file |
| `chmod` | `Result<void>(path, mode)` | |
| `exists` | `bool(path)` | |

Writes update `mtime` and `content_hash`. Every mutating op bumps a `uint64_t vfs_epoch` used by VCS status.

### 7.3 First-boot seed

Created when the store has no nodes:

```
/
  bin/                 # empty; generated utilities land here
  apps/                # generated apps (JSON manifest + source + wasm/html later)
  etc/
    bluebookos.toml    # copy of runtime config
    hostname           # "bluebookos"
  home/
    user/              # cwd at boot
  proc/
    kernel             # synthetic text: model, uptime, epoch
    mounts
  sys/
    prompt/
      bluebookos.uni   # exact bytes of the shipped prompt
  usr/
    share/
      wallpapers/
        Wallpaper1.png
        Wallpaper2.png
  var/
    cache/             # generation cache, files named by hash
    vcs/               # unused as a dir; objects live in sqlite
    log/
      kernel.log
```

Synthetic `/proc/*` files are produced on read, not stored.

### 7.4 Persistence

SQLite schema version 1:

```sql
CREATE TABLE meta (
  key   TEXT PRIMARY KEY,
  value TEXT NOT NULL
);

CREATE TABLE nodes (
  id       INTEGER PRIMARY KEY,
  parent   INTEGER NOT NULL,
  kind     INTEGER NOT NULL,      -- 0 file 1 dir
  name     TEXT NOT NULL,
  mode     INTEGER NOT NULL,
  mtime    INTEGER NOT NULL,
  size     INTEGER NOT NULL,
  hash     BLOB NOT NULL,         -- 32 bytes
  content  BLOB,                  -- null for dirs
  UNIQUE(parent, name)
);

CREATE INDEX nodes_parent ON nodes(parent);
```

`meta` keys: `schema`, `vfs_epoch`, `hostname`, `boot_count`.

Native file: `$BLUEBOOKOS_HOME/store.sqlite` (WAL). WASM uses `/bluebookos/store.sqlite` on IDBFS and synchronizes after boot and commands that change SQLite or the saved session.

Load: read all nodes into RAM at boot. The working set is the OS; it is expected to stay small (tens of MB). Index each directory by name and checkpoint changed and removed nodes in one transaction. Replacing a working tree checkpoints the snapshot. Check the stored epoch before writing and report conflicts to avoid overwriting newer changes. The [schema](src/store/schema.sql) also includes private compiled bytecode, indexed by source hash and engine ABI.

## 8. VCS

Git-like, not git. Content-addressed objects in sqlite. No packfiles, no remotes, no merge in v1. Checkout is hard (working tree becomes the commit tree).

### 8.1 Objects

```cpp
enum class ObjType { Blob, Tree, Commit };

struct Blob  { ByteVec bytes; };
struct TreeEntry { string name; NodeKind kind; Hash hash; uint32_t mode; };
struct Tree  { vector<TreeEntry> entries; };   // sorted by name
struct Commit {
  Hash   tree;
  Hash   parent;      // 32 zero bytes = root commit
  string message;
  string author;      // "user"
  int64_t time;
};

Hash id = sha256(type_tag || 0x00 || payload);
```

Canonical encodings:

- blob: raw bytes
- tree: `"100644 name\0" + hash32` / `"40000 name\0" + hash32` concatenated, names sorted
- commit: UTF-8 text

```
tree <hex>\n
parent <hex>\n          # omitted if none
author user <unix>\n
\n
<message>
```

Tables:

```sql
CREATE TABLE objects (
  hash    BLOB PRIMARY KEY,   -- 32 bytes
  type    INTEGER NOT NULL,
  payload BLOB NOT NULL
);

CREATE TABLE refs (
  name    TEXT PRIMARY KEY,   -- "HEAD", "refs/heads/main"
  hash    BLOB NOT NULL
);

CREATE TABLE index_ents (     -- staging
  path    TEXT PRIMARY KEY,
  hash    BLOB NOT NULL,
  mode    INTEGER NOT NULL
);
```

### 8.2 Operations

| Command | Behavior |
| --- | --- |
| `vcs init` | if no `refs/heads/main`, snapshot `/` (except `/proc` and `/var/log`) as the first commit “boot”, point HEAD and main at it |
| `vcs status` | walk VFS vs HEAD tree; report untracked / modified / staged |
| `vcs add <path>` | hash blob(s), write objects, stage; directories are recursive |
| `vcs commit -m` | write tree from index (or from full snapshot if index empty-but-add-all policy: v1 **snapshot-all tracked + staged**), write commit, move HEAD and current branch |
| `vcs log` | follow parent chain from HEAD, newest first |
| `vcs checkout <id-or-ref>` | restore VFS nodes from that commit tree; refuse if uncommitted dirty unless `--force` |
| `vcs diff [id]` | unified diff of text files vs HEAD or between commits; binary files as “binary” |
| `vcs branch [name]` | list, or create at HEAD |
| `vcs show <id>` | commit metadata + patch |

Untracked by default: `/proc/**`, `/var/log/**`. `/var/cache/**` is tracked only if the user adds it.

Short ids: first 8 hex chars if unique.

### 8.3 Snapshot helper

`Hash snapshot_tree(NodeId dir)` writes blobs for files and trees for dirs, returns the tree hash. Used by init, commit, and generate-cache checkpoints.

## 9. Kernel

The kernel is a tool-using LLM loop. It is not a Unix syscall table exposed to user C. User C/JSON apps in v1 are generated files the user runs through the kernel (`exec`) or opens in the UI.

### 9.1 Session

```cpp
struct Message {
  enum Role { System, User, Assistant, Tool } role;
  string content;
  string tool_name;     // tool role
  string tool_call_id;
  vector<ToolCall> tool_calls;  // assistant
};

struct ToolCall {
  string id;
  string name;
  json   args;
};

struct Session {
  vector<Message> history;   // does not include the system prompt
  string cwd;                // default /home/user
  uint64_t turn;
};
```

Persist session as `$BLUEBOOKOS_HOME/session.json` (native) / `/bluebookos/session.json` (WASM). Use the context budget in §13 to select the most recent complete turns for each request, including tool calls and their results. Leave persisted history intact when reducing a request. Never drop the system prompt or send it alone in response to a user turn.

### 9.2 Kernel addendum

Appended to `bluebookos.uni` as a second system piece (same `system` role, concatenated with a blank line). The addendum is the only place the model is told about syscalls. It must not contradict the sealed-universe rules in `bluebookos.uni`. Wording:

- You operate BluebookOS.
- Use tools to read and write the filesystem and the version store.
- Generated programs, icons, wallpaper, and scripts go under `/apps`, `/bin`, `/usr/share`, and `/var/cache`.
- Reuse a cached artifact when `/var/cache/<sha256>` or a matching `/apps/<name>/manifest.json` exists.
- Do not mention hidden machinery. Speak as Aria when in dialog.

Keep the addendum under ~80 lines.

### 9.3 Tool loop

```
boot:
  load uni, seed vfs, vcs init if needed, restore session
  optional: one assistant boot line, no tools required

on user input (terminal line or chat box):
  history.push(User, text)
  loop at most 8 tool rounds:
    req = assemble(system=uni+addendum, history)
    reply = llm.chat(req, tools=KERNEL_TOOLS, stream=true)
    if reply.tool_calls:
      history.push(Assistant with tool_calls)
      for each call:
        result = dispatch(call)
        history.push(Tool, result.json, call.id)
      continue
    else:
      history.push(Assistant, reply.text)
      display text in chat + terminal
      break
  persist session + vfs
```

Stream tokens into the chat panel. Tool JSON is not shown to the user; a one-line inspector event is (`fs.write /apps/clock/main.cpp`).

Hard cap: 8 rounds. On cap, surface `Err::Overflow` in the inspector and a short Aria line.

### 9.4 Tool schema

OpenAI `tools` array, `type: function`, `strict` where the local server honors it. Names:

**Filesystem**

| name | args | result |
| --- | --- | --- |
| `fs_stat` | `path` | node json |
| `fs_list` | `path` | array of dirents |
| `fs_read` | `path` | `{ "text" }` or `{ "base64", "media" }` if binary |
| `fs_write` | `path`, `text` or `base64`, `mkdirs` bool | `{ "id", "hash" }` |
| `fs_mkdir` | `path`, `recursive` | `{ "id" }` |
| `fs_remove` | `path`, `recursive` | `{}` |
| `fs_rename` | `src`, `dst` | `{}` |
| `fs_cd` | `path` | `{ "cwd" }` — updates session.cwd after stat-as-dir |

**VCS**

| name | args | result |
| --- | --- | --- |
| `vcs_status` | | `{ "branch", "head", "entries": [...] }` |
| `vcs_add` | `path` | `{ "staged": n }` |
| `vcs_commit` | `message` | `{ "id" }` |
| `vcs_log` | `limit` | array of `{ id, parent, message, time }` |
| `vcs_checkout` | `ref`, `force` | `{ "head" }` |
| `vcs_diff` | `ref?`, `path?` | `{ "patch" }` |
| `vcs_branch` | `name?` | list or `{ "created" }` |

**Kernel**

| name | args | result |
| --- | --- | --- |
| `kernel_info` | | `{ "model", "endpoint", "context_tokens", "max_tokens", "uptime", "cwd", "head", "epoch" }` |
| `kernel_exec` | `path`, `argv` json array | `{ "stdout", "stderr", "code" }` |
| `kernel_generate` | `kind`, `name`, `spec` | `{ "path", "cached", "hash" }` |
| `cache_get` | `key` | `{ "hit", "path" }` |
| `cache_put` | `key`, `path` | `{ "hash" }` |

`kind` for `kernel_generate`: `app` | `icon` | `wallpaper` | `utility` | `plugin` | `script`.

The terminal and `kernel_exec` share `Tools::run_program`. Resolve an applet before looking up an installed plugin. A reserved host command reports that it requires Host. An unknown valid program name generates and installs a JavaScript utility as described in §11. The tool accepts a bare name or `/bin/NAME` with string arguments. Only a user action in the terminal UI can request a host session.

Tool results are JSON text. Bound the transcript to 64 KiB per tool result, report truncation and keep pipeline bytes independent of the transcript.

## 10. Generation and cache

`kernel_generate` is how the OS grows.

1. Build a cache key: `sha256(kind || '\n' || name || '\n' || spec || '\n' || uni_hash)`.
2. If `/var/cache/<hex>` exists, copy or link into the destination and return `cached: true`.
3. Else ask the LLM (same session or a one-shot child request with tools disabled) for the artifact:
   - `app`: directory `/apps/<name>/` with `manifest.json`, `main.cpp` or `ui.json`, optional `icon.png` (base64 in the model reply, decoded)
   - `icon`: PNG bytes under `/usr/share/icons/<name>.png`
   - `wallpaper`: PNG under `/usr/share/wallpapers/<name>.png`
   - `utility` or `plugin` uses the compiled runtime in §11 and the canonical cache kind `utility`
   - `script` stores an artifact under `/bin/<name>`
4. Write `/var/cache/<hex>` as a JSON envelope containing text or encoded files.
5. `vcs_add` the destination (do not auto-commit).

`manifest.json`:

```json
{
  "name": "clock",
  "type": "json-ui",
  "version": 1,
  "entry": "ui.json",
  "icon": "icon.png",
  "generated": true
}
```

`type` values in v1: `json-ui`, `script`. `json-ui` is a tiny immediate widget tree rendered in an ImGui window (§13.5). This is the “JSON and C rounding out the desktop” path: C++ is the host; JSON describes generated gadgets.

## 11. Compiled programs and JavaScript plugins

Build the [C++ applet registry](src/kernel/applets.cpp) into the common kernel library linked by the native and Emscripten targets. Applets take an argument vector, a VFS, a working directory and a byte stream. They return stdout, diagnostics and status. Their operation is independent of the model and of software installed on the host. Commands with the same names in the virtual filesystem cannot override them.

For a new utility, supply the raw system prompt, the name, specification and optional first example arguments to a one-shot model call with tools disabled. Request JavaScript source directly to avoid a second layer of escaping for regular expressions. Accept a source envelope with `files["main.js"]` as well. Compile the source locally with QuickJS-NG. Validate the entry point and, for an interactive request, perform the first invocation before installation. Stage `/bin/NAME`, save the source envelope and persist the private compiled bytecode atomically. Never deserialize bytecode from user-editable files or from the model.

The entry point is synchronous `main(argv, cwd, stdin)`. Exclude the command name from `argv`. Send piped text only to the local runtime. Support `print`, `console.log`, `console.error`, primitive returns and a structured `{stdout, stderr, code}` result. Bound source and combined output to 64 KiB each, UTF-8 input to 1 MiB, heap to 16 MiB and stack to 192 KiB. Check a one-second deadline via the engine interrupt handler. Do not expose host bindings, module loaders or browser APIs.

Reuse an installed utility by name with fresh arguments. Its content hash identifies bytecode for the current engine ABI. Recompile from source on edit, ABI mismatch or digest failure. Installed source, source cache and persistent bytecode have no time-based expiry. The in-memory working set holds up to 64 compiled programs. A deliberate generation request with a different specification must preserve an existing installation and return a conflict.

## 12. LLM client

OpenAI-compatible `POST {base}/chat/completions`.

The first-boot VFS snapshot at `/etc/bluebookos.toml` contains these defaults.

```toml
[llm]
base_url = "http://127.0.0.1:9931/v1"
api_key  = "local"
model    = "huihui-qwen3-omni-30b-a3b-instruct-abliterated"
timeout_ms = 600000
temperature = 0.7
max_tokens = 4096
context_tokens = 131072

[ui]
wallpaper = "/usr/share/wallpapers/Wallpaper1.png"
theme = "dark"

[home]
# native only; ignored in WASM
# path = "~/.bluebookos"
```

The native desktop and daemon use `LLMClient::Config` as the single source of defaults. `BLUEBOOKOS_HOME` defaults to `~/.bluebookos`. Nonempty `BLUEBOOKOS_LLM_URL` and `BLUEBOOKOS_LLM_MODEL` override the endpoint and model at startup. The `BLUEBOOKOS_LLM_CONTEXT` environment variable selects a per-sequence context budget of 8192 through 131072 tokens. Invalid values log a warning and use the default of 131072. The daemon also supports `--llm URL` with precedence over `BLUEBOOKOS_LLM_URL`. Fresh stores receive the resolved URL and model as a virtual config snapshot. Existing snapshots do not configure the process. The `info` builtin reports the active settings.

The deployment uses Huihui Qwen3-Omni 30B A3B Instruct Abliterated via `local-omni.service`. The shared server uses 2× YaRN scaling from a 65,536-token training context. The two slots draw from one 131,072-token cache. Effective recall in the extended range must be tested separately. BluebookOS submits text and tools. Keep the provider's chat template defaults and omit thinking overrides. CMake embeds `src/kernel/tools.json` in both executables.

Request body:

```json
{
  "model": "...",
  "temperature": 0.7,
  "max_tokens": 4096,
  "stream": true,
  "messages": [ { "role": "...", "content": "..." } ],
  "tools": [ ... ],
  "tool_choice": "auto"
}
```

The SSE parser collects `choices[0].delta.content` and `delta.tool_calls` by index, including deltas with null content. A finish reason or `data: [DONE]` marks completion. Parse arguments only after the full call arrives. An assistant message carries the tool call ID, name and JSON-encoded arguments. Its result uses the same `tool_call_id`. Trim complete turns together when fitting history to the token budget.

WASM CORS: the app is served from `http://127.0.0.1:<port>`. Document that the LLM server must send `Access-Control-Allow-Origin` or the user must run `bluebookosd` as a proxy (`/v1/*` forwarded). `bluebookosd` always proxies `/v1` to `base_url` to make the WASM UI work.

Errors: connection refused, HTTP 4xx/5xx, empty choices → inspector + Aria one-liner. Do not crash the frame loop.

## 13. Prompt assembly

```cpp
struct Assembled {
  vector<WireMessage> messages; // system first
  int approx_tokens;
};

Assembled assemble(const Uni& uni, string addendum, const Session& s, int token_budget);
```

`Uni` is the parsed JSON of `bluebookos.uni` plus the original raw string. Always send the **raw file text** as the system content, not a re-serialized JSON (key order and whitespace in the file are canonical). Validate on load: top-level object has `bluebookos_system`. If missing, refuse to boot with a UI error.

Estimate tokens with `ceil(utf8_bytes / 4)` and allow for message markers and tool IDs. From `context_tokens`, reserve the tool schema, `max_tokens` for the response and 512 tokens of template overhead. Drop oldest turns from the request first as in §9.1. For llama.cpp HTTP 400 `exceed_context_size_error`, retry with half as many turns rounded up. Never retry tool actions. If the newest turn alone cannot fit, report a context error.

`bluebookos.uni` is also always present at `/sys/prompt/bluebookos.uni` so the kernel can `fs_read` it.

## 14. UI

Single `frame()`:

1. Clear with wallpaper (full-viewport image, letterboxed).
2. `ImGui::DockSpaceOverViewport` with passthrough so wallpaper shows in empty dock.
3. Main menu: **System** (reboot seed, quit), **Files**, **Terminal**, **Kernel**, **VCS**, **Apps**, **Wallpaper**.
4. Status bar: `cwd` · `branch@shorthead` · `model` · `llm up/down`.

### 14.1 Terminal

Use the `BluebookOS:<cwd>$ ` prompt with up/down history. The native and WASM desktops share libvterm with 2,000 lines of scrollback. The web terminal uses xterm.js with 10,000 lines. Provide tabs, copy, paste, search, clear, font size, expand, help and a visible Host toggle. Host sessions use a separate display and input path for raw PTY traffic, resize, keyboard, mouse, bracketed paste, alternate screens and terminal replies. Restore the virtual terminal on disconnect.

### 14.2 File manager

Left: tree from `/`. Right: listing of cwd. Double-click dir to enter; file to open a viewer (text edit for UTF-8, hex for binary, image for PNG). Buttons: new file, new dir, delete, rename. Dirty text files save with `Ctrl+S` via `fs_write`.

### 14.3 Kernel inspector

Tables: last tool calls, last HTTP status, context token estimate, boot count, vfs epoch. Button “clear session”.

### 14.4 VCS panel

Status list, log list, diff view, commit message box + button, checkout input.

### 14.5 Chat

Scrollback of user and Aria lines (assistant content). Input box. This is the kernel dialog surface. Do not add a second “assistant” tab.

### 14.6 json-ui apps

`ui.json` v1 widget set, rendered in an ImGui window named `manifest.name`:

```json
{
  "title": "Clock",
  "widgets": [
    { "type": "label", "id": "t", "text": "00:00" },
    { "type": "button", "id": "tick", "text": "Now" }
  ]
}
```

Types: `label`, `button`, `input`, `text`, `image`. Button click sends a kernel user message `app <name> click <id>` so the model can `fs_write` the json and the panel reloads. Host also updates `label` with id `t` to `strftime` locally if `name=="clock"` is not special-cased — do **not** special-case apps; always go through files + kernel. The host clock is the terminal builtin `date` only.

Keep the widget set this small on purpose.

## 15. Platform

### 15.1 Native `main.cpp`

`sokol_main` → `init` (db, vfs, uni, imgui), `frame`, `cleanup` (WAL checkpoint, join HTTP). Window title `BluebookOS`. Default 1400×900.

### 15.2 WASM

Use Emscripten WebGL2, memory growth, Asyncify, fetch via EM_ASYNC_JS and IDBFS. Canvas full window. `index.html` loads the wallpaper as `<style>` fallback before WASM starts.

First frame: `FS.mkdir('/bluebookos'); FS.mount(IDBFS, {}, '/bluebookos'); FS.syncfs(true, ...)`.

### 15.3 `bluebookosd`

The [Linux user service](deploy/bluebookosd.service) starts `~/.local/bin/bluebookosd --bind 127.0.0.1 --port 9601 --www build/native/web --lan-terminal ~/Projects/BluebookOS/deploy/bluebookos-guest` with `BLUEBOOKOS_ROOT=~/Projects/BluebookOS` and `BLUEBOOKOS_HOME=~/.bluebookos`. It requests `local-omni.service` for the loopback model endpoint. Remote clients can connect with `ssh -N -L 9601:127.0.0.1:9601 linux-host` and open `http://127.0.0.1:9601`. See the [deployment instructions](README.md#run-on-linux).

The optional [private LAN listener](README.md#private-lan-access) serves the web shell over HTTPS on port 9601. It binds only configured private interface addresses and accepts clients from the selected subnets. It forwards the shell page, wallpaper, health check and web shell API. Browser input requires same-origin JSON. The raw model routes remain local.

The daemon serves these routes.

- `GET /` `GET /bluebookos.js` `GET /bluebookos.wasm` `GET /wasm.js` `GET /assets/*` — static
- `GET /health` — daemon liveness
- `GET /v1/*` and `POST /v1/*` — proxy to the loopback LLM
- `GET /api/state`, `GET /api/ls`, `GET /api/read` — web shell state and virtual files
- `POST /api/input` defaults to `mode: "terminal"` for program execution and accepts `mode: "chat"` for dialog. Terminal requests can include dimensions, cwd and epoch to avoid retransmitting unchanged file listings.
- `POST /api/pty` on the loopback daemon handles open, input, output, resize, close, visitor listing and disconnection. Only the [private LAN listener](deploy/bluebookos-lan.conf) forwards a visitor identity, with replaced headers. Require the local owner launcher for the owner shell and for managing other sessions. LAN clients open a new isolated process directly. Bind its session token to the visitor address and origin. Reject cross-origin requests. Keep all PTY state and authorization out of model requests and the VFS.

### 15.4 Embedded assets

CMake `file(READ ... HEX)` or `incbin` for `bluebookos.uni` and both wallpapers so the binary boots without a cwd. On disk copies still exist for editing. Boot copies them into the VFS if the VFS copies are missing.

## 16. Build

CMake ≥ 3.20. Generator: Ninja.

```
cmake -S . -B build/native -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/native
cmake --install build/native --prefix "$PWD/build/dist/native"

# After activating emsdk
emcmake cmake -S . -B build/wasm -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/wasm
cmake --install build/wasm --prefix "$PWD/build/dist/wasm"
```

From `build/dist/native`, run `./bluebookosd --www web` for the browser terminal or `./bluebookosd --www ../wasm` for the WASM desktop. Each installation includes the notices described in §24.

CMake uses `FetchContent` for pinned dependencies. See [THIRD_PARTY.md](THIRD_PARTY.md) for the component list and licenses.

Host packages (user-space if no root):

- `g++` already present
- `cmake` and `ninja` in `~/.local/bin` (already installed on this machine)
- emsdk cloned to `~/emsdk` (install if missing; no sudo)
- If Sokol’s Linux backend needs X11/GL headers, `apt-get download` the `-dev` debs and `dpkg-deb -x` into `third_party/sysroot`, then pass `--sysroot` / `CMAKE_PREFIX_PATH`. Do not require sudo.

Run CTest in both build directories. Emscripten runs the shared suites in Node. The [verification instructions](README.md#verification) cover the daemon, model fixture and real HTTPS proxy.

## 17. Boot sequence

1. Parse CLI: `--home`, `--llm`, `--daemon`, `--port`, `--reset`.
2. Resolve home. Create directories.
3. Open SQLite, initialize the schema and load nodes. If empty, seed (§7.3) and `vcs init`.
4. Load `bluebookos.uni` from embed; if VFS file differs, keep VFS file (user edits win).
5. Use the resolved startup configuration from §12 for the kernel and the VFS seed.
6. Restore `session.json` if present.
7. Probe LLM `GET {base}/models` (timeout 2s). Status bar uses the result. Do not block UI.
8. Enter frame loop. Print terminal banner:

```
BluebookOS
type help
```

`--reset` deletes nodes, objects, session; reseeds; does not delete `config.toml`.

## 18. Terminal commands

| Command | Action |
| --- | --- |
| `help`, `busybox --list`, `man NAME` | Show shell help, the compiled command registry or an applet's supported options |
| `busybox --list-host` | Show names reserved for host software |
| `NAME args`, `run NAME args`, `/bin/NAME args` | Execute the shared program dispatcher |
| `busybox NAME args` | Execute only a compiled applet |
| `cd [path]` | Change the virtual working directory |
| `git ...`, `vcs ...` | Virtual status, log, branch, add, commit or diff |
| `info` | Inspect the configured kernel |
| `ask TEXT` | Send the remaining text to chat |
| `attach` | Display the Host confirmation in the interactive terminal |

Ignore empty lines. Support single and double quotes, escaped characters, filename globbing, redirection, pipes, command sequences and conditional execution. Preserve binary data within pipelines. Send only stdout to pipes and output files. Batch `sh`, `ash` and `hush` use the same parser with compiled applets and local `cd`. See the [command guide](README.md#terminal-quick-start) for limitations.

## 19. Logging

Native: `$BLUEBOOKOS_HOME/kernel.log` plus stderr. WASM: ring in inspector, also `/var/log/kernel.log` in VFS. Levels: `info`, `warn`, `error`. Never log full prompts by default (`[log] prompts=false`).

## 20. Security and isolation

- VFS is the only filesystem the kernel tools see. No host path escape. Native may not `open(2)` anything except `BLUEBOOKOS_HOME` and read-only assets.
- WASM has no host FS besides IDBFS `/bluebookos`.
- LLM URL is user config. Default is localhost.
- Do not eval model-produced C++ in-process in v1. Generated `main.cpp` is stored as text. Running it is out of scope until a later WASM compile step.
- Host proxies input and terminal output between the client and a real process on the server. Local owners can run their own shell. Each LAN tab opens an isolated PTY immediately, without a pairing code or operator interaction. Give guests private temporary storage, read-only system tools and no owner credentials or external network access. If isolation fails, end the session. Verify the private LAN certificate.

## 21. Testing (minimum)

- `test_hash`: known SHA-256 vector
- `test_vfs`: mkdir/write/read/list/remove/rename/normalize `..`
- `test_vcs`: init, add, commit, log, modify, diff, checkout restores bytes
- `test_prompt` checks prompt loading, system placement and trimming whole turns including large tool results.
- `test_tools` checks the runtime model and virtual config, a 120K estimated prompt, context overflow and retry, split SSE function arguments, matching call IDs, incomplete responses, and `fs_write` followed by `fs_read` through `dispatch`.
- Manual: native window opens; WASM `index.html` shows the shell

## 22. Implementation order

1. types, hash, vfs in RAM, tests
2. sqlite persist + seed
3. vcs + tests
4. uni load + assemble
5. llm client (native), tool loop with fs/vcs tools
6. generate/cache, compiled applets and JavaScript runtime
7. ImGui shell panels
8. WASM port + IDBFS + fetch
9. `bluebookosd` proxy
10. wallpapers, theme, polish

Do not start at the UI. Kernel and VFS must pass tests before Sokol is wired.

## 23. Naming

Use **BluebookOS** for the product and repository folder. The CMake project and desktop executable are `bluebookos`. The daemon is `bluebookosd`. The system prompt file is `assets/bluebookos.uni`. The terminal prompt starts with `BluebookOS:` followed by the current directory.

## 24. License and third_party

BluebookOS code is licensed under Apache-2.0. Third-party components retain their own licenses. Distribute the complete installation directory, including `LICENSE`, `licenses.txt`, `THIRD_PARTY.md`, `dependency-sources.tsv` and the notices shipped with the web assets.
