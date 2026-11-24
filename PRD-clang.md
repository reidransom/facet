# PRD: `premap` — Multi-CDN URL Rewriter (C / Clang)

> **Repository:** `~/src/premap`
> **Status:** Draft v2 (Finalized Architecture — C Implementation)
> **Implementation Language:** C17 (compiled with Clang)
> **Companion Upstream Tool:** `cdnware` ([`~/src/cdnware`](file:///home/reid/src/cdnware))

---

## 1. Problem Statement & Motivation

In `cdnware`, asset revisioning (content hashing and flattening) and CDN URL rewriting are tightly coupled: intra-asset references inside CSS/JS are rewritten to absolute CDN URLs **before** computing content hashes. This creates three limitations:

1. **Content hashes diverge across CDNs and environments** — changing a CDN domain or path prefix alters CSS/JS bytes before hashing, producing different filenames (`app.<hash>.css`) for `dev`, `staging`, `prod`, and failover CDNs from the exact same source build.
2. **Single-destination limitation** — a single site cannot easily route different asset types to different CDN origins (e.g., images to a media CDN, JS/CSS to a static CDN, fonts to the site's primary origin).
3. **Destructive in-place mutation** — mutating `_site` in place prevents fanning one build out to multiple CDN targets without rebuilding the site.

**`premap`** is a standalone, offline native C CLI tool that decouples URL rewriting from asset revisioning:

- **Relative URLs are used solely during upstream hashing** so every revved asset gets a single canonical, CDN-independent hash/filename (`app.1f81c53a.css`, `hero.e15d28a4.webp`).
- **`premap` always writes absolute URLs** into all rewritten HTML, CSS, JS, JSON, SVG, XML, and webmanifest files — including inside revved textual assets — **without re-hashing or renaming files**.

---

## 2. Goals & Non-Goals

### Goals
- **Identical asset filenames/hashes across all CDNs and environments**: A single upstream revision pass assigns canonical hashes using relative intra-asset references; `premap` preserves those exact filenames across every target.
- **Always-absolute output URLs**: Every rewritten reference in HTML, CSS, JS, and other configured textual files (both site files and revved textual assets) becomes a full absolute URL (`https://...`), enabling seamless cross-CDN references (e.g., CSS on `cdn.example.com` referencing an image on `media.example.com`).
- **Manifest-driven input**: Consumes a JSON manifest (`sourceKey -> canonicalRevvedPath`) from a file or `stdin`, paired with an immutable built site directory.
- **Multi-CDN routing**: Routes assets within a single site to different named CDN destinations using ordered glob rules.
- **Multi-environment targets**: Supports isolated target profiles (`dev`, `staging`, `prod`, failover providers) from one config file.
- **Upgraded byte scanner everywhere**: Fast, format-agnostic, binary-safe, single-pass multi-pattern replacement in C with **both left- and right-boundary guards** so third-party URLs and prefix-colliding paths are never corrupted.
- **Non-destructive fan-out by default**: Writes each target to `--out <dir>`, with opt-in `--in-place` mutation.
- **Offline, atomic, minimal & deterministic**: Single native C binary with zero runtime dependencies, zero network calls, zero credential reads, secret-redacted config errors, fail-before-write atomicity, and deterministic JSON manifest output to `stdout`.

### Non-Goals (v1)
- **No asset hashing, bundling, or flattening**: Owned by the upstream revver (`cdnware` or equivalent).
- **No external asset downloading or Google Fonts self-hosting**: Owned upstream.
- **No CDN uploading, cache invalidation, or auth/policy lookups**: Owned by downstream deployers (e.g., Takeoff, `rclone`, `aws s3 sync`).
- **No image-transformation CDN adapters** (e.g., Cloudflare Images, Imgix, Cloudinary query/path transforms or `srcset` width expansion): Deferred to v2.

---

## 3. Architecture & End-to-End Flow

```mermaid
flowchart LR
    SSG["Static Site Generator"] --> Rev["Upstream Revver (cdnware --relative-assets --no-rewrite-site)"]
    Rev -->|"Immutable Site + Revved Assets (relative refs for hashing)"| Premap["premap (C17 / Clang)"]
    Rev -->|"Canonical JSON Manifest (file or stdin)"| Premap
    Cfg["premap.{toml,yaml,json} + CLI Flags"] --> Premap
    Premap -->|"--target prod --out _site-prod"| OutProd["_site-prod/ (all absolute URLs) + Prod Manifest"]
    Premap -->|"--target dev --out _site-dev"| OutDev["_site-dev/ (all absolute URLs) + Dev Manifest"]
    Premap -->|"--target failover --out _site-failover"| OutFail["_site-failover/ (all absolute URLs) + Failover Manifest"]
```

### 3.1 How Relative Hashing + Absolute Rewriting Work Together

Trace of a concrete example (`assets/css/app.css` referencing `url("../images/hero.webp")`):

1. **Upstream (`cdnware --relative-assets --no-rewrite-site _site`)**:
   - Hashes `assets/images/hero.webp` → `e15d28a4` → writes `assets-rev/hero.e15d28a4.webp`.
   - Rewrites `url("../images/hero.webp")` inside `app.css` to the canonical relative revved path `url("./hero.e15d28a4.webp")`.
   - Hashes those relative-ref bytes → `1f81c53a` → writes `assets-rev/app.1f81c53a.css` (containing `url("./hero.e15d28a4.webp")`).
   - Leaves `_site/index.html` untouched (`<link href="/assets/css/app.css">`).
   - Emits canonical manifest to `stdout`:
     ```json
     {
       "/assets/css/app.css": "/assets-rev/app.1f81c53a.css",
       "/assets/images/hero.webp": "/assets-rev/hero.e15d28a4.webp"
     }
     ```
2. **Downstream (`premap --manifest - --target prod --out _site-prod _site`)**:
   - Routes `*.css` → `static` (`https://cdn.example.com/prod/`) and `*.webp` → `media` (`https://media.example.com/prod/`).
   - Computes target URL map:
     - `/assets/css/app.css` → `https://cdn.example.com/prod/app.1f81c53a.css`
     - `/assets/images/hero.webp` → `https://media.example.com/prod/hero.e15d28a4.webp`
   - Rewrites `_site-prod/index.html`:
     - `<link href="https://cdn.example.com/prod/app.1f81c53a.css">`
   - Rewrites `_site-prod/assets-rev/app.1f81c53a.css` (**preserving filename `app.1f81c53a.css`**):
     - `url("https://media.example.com/prod/hero.e15d28a4.webp")`
   - Copies/hardlinks binary `_site-prod/assets-rev/hero.e15d28a4.webp` untouched.
   - Emits target manifest to `stdout`:
     ```json
     {
       "/assets/css/app.css": "https://cdn.example.com/prod/app.1f81c53a.css",
       "/assets/images/hero.webp": "https://media.example.com/prod/hero.e15d28a4.webp"
     }
     ```

### 3.2 Operational Semantics of Hash vs. Final Bytes

> [!IMPORTANT]
> **Filename Hash Meaning:** For binary assets (`webp`, `png`, `woff2`, `wasm`, etc.), the filename hash equals the hash of the final deployed bytes across every CDN. For **rewritten textual assets** (`css`, `js`, `svg`, etc.), the filename hash is the hash of the **canonical relative-ref asset**, while the emitted file contains target-specific absolute URLs.
>
> **Implications for Deployers:**
> - **Separate target buckets/prefixes (`dev` vs `prod` vs `failover`)**: Every target gets its own absolute-URL bytes at the same canonical filename cleanly.
> - **Source changes**: Editing `hero.webp` changes its hash → changes `./hero.<hash>.webp` during upstream hashing → cascades a new hash to `app.<new-hash>.css`, preserving full cache-busting.
> - **Routing-only changes on the same bucket**: If an operator changes a CDN route (e.g., moving `hero.webp` from `cdn-a` to `cdn-b`) without editing source files, `app.1f81c53a.css` retains its filename while its bytes change. Uploaders that skip existing remote objects by filename alone (such as Takeoff without `--checksum`) must be run with `--checksum` or force-upload when changing routing rules.

---

## 4. Input Manifest Contract

Supplied via `--manifest <path>` or `--manifest -` (`stdin`). Expected format is a flat JSON object mapping UTF-8 string keys to UTF-8 string values (`string -> string`):

```json
{
  "/assets/css/app.css": "/assets-rev/app.1f81c53a.css",
  "/assets/images/hero.webp": "/assets-rev/hero.e15d28a4.webp",
  "https://fonts.googleapis.com/css2?family=Inter": "/assets-rev/7b9c...e1.a2b3c4d5.css"
}
```

### Key & Value Rules
- **Strict JSON validation**: Top-level value must be a JSON object with string-only values; non-string values, nested objects/arrays, invalid UTF-8, embedded NUL bytes (`\u0000`), and duplicate keys are rejected.
- **Source keys**:
  - Local keys must start with `/`, use `/` separators, and contain no `..` segments, queries, or fragments.
  - External URL keys (`https://...`, as emitted by `cdnware` when `external_hosts`/`google_fonts` are enabled) are accepted and rewritten in site/asset files to the mapped destination CDN URL.
- **Canonical revved values**:
  - Must be root-relative (`/assets-rev/app.1f81c53a.css`) or relative (`assets-rev/app.1f81c53a.css`) paths using `/` separators, with no scheme/origin, no `..`, no query, and no fragment.
  - Multiple source keys may share the same revved value (e.g., deduplicated identical assets or external URL + local `.cdnware` staged path).
- **Empty manifest (`{}`)**: Succeeds cleanly; mirrors `<inputDir>` to `--out` (or no-ops with `--in-place`) and prints `{}` to `stdout`.

---

## 5. Configuration, Destinations & Routing

### 5.1 Formats & Precedence
- **Supported formats**: `.toml`, `.yaml`/`.yml`, `.json`.
- **Auto-discovery**: When `--config` is omitted, check `CWD` for `premap.toml`, `premap.yaml`, `premap.yml`, `premap.json` (first match wins). `--config -` disables discovery.
- **Precedence**: `CLI flags > selected target overrides > top-level config > built-in defaults`.
- **Strict schema & secret redaction**: Unknown keys and malformed types are hard errors. Error messages **must never echo raw values** from config files (so unrelated tables or credentials in shared configs are never leaked).

### 5.2 Config Schema Example (`premap.toml`)

```toml
# Directories relative to INPUT_DIR
src_dir = "assets"               # Source assets directory (never modified)
rev_dir = "assets-rev"           # Revved assets directory (textual files rewritten in output)

rewrite_extensions = [
  ".css", ".html", ".js", ".json", ".mjs", ".svg", ".toml", ".webmanifest", ".xml"
]

default_destination = "static"

# Named destinations — every destination resolves to an absolute base_url
[destinations.static]
base_url = "https://cdn.example.com/site/prod/assets-rev/"
path_layout = "flatten"          # "preserve" | "flatten" | "strip_prefix"
encode_paths = true              # Strict RFC 3986 uppercase %HH encoding

[destinations.media]
base_url = "https://media.example.com/site/prod/"
path_layout = "strip_prefix"
strip_prefix = "/assets-rev/"
encode_paths = true

[destinations.primary_origin]
# Even "same-origin" assets emit absolute URLs under the site's origin
base_url = "https://www.example.com/assets-rev/"
path_layout = "strip_prefix"
strip_prefix = "/assets-rev/"
encode_paths = true

# Optional: rewrite excluded/unrevved local asset references (e.g. /assets/app.css.map)
# to an absolute site origin URL instead of leaving them root-relative
# unrevved_origin = "https://www.example.com"

# Ordered multi-CDN routing rules (first match wins; matched against manifest source key)
[[routes]]
match = ["**/*.webp", "**/*.avif", "**/*.png", "**/*.jpg", "**/*.jpeg"]
destination = "media"

[[routes]]
match = ["**/*.woff2", "**/*.woff"]
destination = "primary_origin"

# Isolated environment / provider target profiles (no implicit cross-target inheritance)
[targets.prod]
[targets.prod.destinations.static]
base_url = "https://cdn.example.com/site/prod/assets-rev/"
[targets.prod.destinations.media]
base_url = "https://media.example.com/site/prod/"
[targets.prod.destinations.primary_origin]
base_url = "https://www.example.com/assets-rev/"

[targets.dev]
[targets.dev.destinations.static]
base_url = "https://cdn-dev.example.com/site/dev/assets-rev/"
[targets.dev.destinations.media]
base_url = "https://media-dev.example.com/site/dev/"
[targets.dev.destinations.primary_origin]
base_url = "https://dev.example.com/assets-rev/"

[targets.failover]
[targets.failover.destinations.static]
base_url = "https://backup-cdn.example.net/site/prod/assets-rev/"
[targets.failover.destinations.media]
base_url = "https://backup-cdn.example.net/site/prod/media/"
[targets.failover.destinations.primary_origin]
base_url = "https://www.example.com/assets-rev/"
```

### 5.3 Destination URL Construction Rules
Every destination always produces a **full absolute URL**:

1. **Path layout transform** applied to the manifest's canonical revved path (`revvedPath`):
   - `preserve`: Keep normalized relative path without leading `/` (e.g., `assets-rev/css/app.1f81c53a.css`).
   - `flatten`: Use basename only (e.g., `app.1f81c53a.css`). Conflicting distinct revved paths flattening to the same filename on the same destination fail the run.
   - `strip_prefix`: Strip `strip_prefix` (e.g., `/assets-rev/`) and keep the remainder. Fails if a routed asset does not start with `strip_prefix`.
2. **RFC 3986 Path Encoding (`encode_paths = true` by default)**:
   - Matches `cdnware` / `Takeoff`: ASCII `A-Za-z0-9`, `-`, `.`, `_`, `~`, and `/` remain literal; every other UTF-8 byte uses uppercase `%HH`.
3. **Origin joining**:
   - Join canonical validated `base_url` (guaranteed trailing `/`) + encoded relative path.
4. **Strict `base_url` validation**:
   - Must be `https://` by default (opt-in `--allow-http` / `allow_http = true` for local loopback/testing).
   - Must have a non-empty hostname and a path ending in `/`.
   - Must **not** contain userinfo/credentials, `?query`, `#fragment`, empty path segments (`//`), dot segments (`.` or `..`), backslashes, control characters, or percent-encoded path separators (`%2f`/`%2F`/`%5c`).

### 5.4 Routing Rules
- Glob patterns use `doublestar` syntax (`*`, `**`, `?`, `[abc]`, `{a,b}`), case-insensitive, matched against the manifest **source key** (leading `/` stripped for local keys; full URL for external keys). Implemented in-tree in C with bounded recursion/brace expansion to guarantee linear/polynomial worst-case runtime (no ReDoS).
- **First match wins**; unmatched keys route to `default_destination`.
- All destination names referenced in `routes` or `default_destination` must be defined in the selected target (fail-fast).
- **Zero-config CLI mode**: Passing `--cdn https://cdn.example.com/assets/` synthesizes a single default destination (`flatten` or `--path-layout`) without requiring a config file.

---

## 6. URL Rewriting Engine (Upgraded Byte Scanner)

`premap` uses a fast, format-agnostic, binary-safe **single-pass multi-pattern byte scanner** written in C with strict left- and right-boundary guards across all configured textual files.

### 6.1 File Scope
- **Skipped**: `<inputDir>/<src_dir>` (source assets are never rewritten), plus any `--exclude-dir` directories and `--out` if nested.
- **Rewritten site files**: Every regular file outside `src_dir` and `rev_dir` whose lowercased extension is in `rewrite_extensions`.
- **Rewritten revved textual assets**: Every regular file inside `rev_dir` whose lowercased extension is in `rewrite_extensions`.
- **Untouched files**: All other files (including binary revved assets like `.webp`, `.png`, `.woff2`, `.wasm`) are copied/linked byte-for-byte without scanning.

### 6.2 Search Token Construction

| File Context | Tokens Matched | Replaced With |
| --- | --- | --- |
| **Site files** (HTML, JS, JSON, XML, etc.) | 1. Manifest source keys (`/assets/...`, plus external `https://...` keys)<br>2. Optional (`--match-revved`): canonical revved paths (`/assets-rev/...`)<br>3. Both RFC 3986 encoded and literal variants of each path | Target absolute CDN URL |
| **Revved textual assets** (`assets-rev/*.css`, `*.js`, `*.svg`, etc.) | 1. Canonical **relative revved paths** resolved from the current asset's directory inside `rev_dir` (e.g., `./hero.e15d28a4.webp` for flat layouts, or `../img/hero.e15d28a4.webp` for nested layouts — both `./` and bare relative forms if needed)<br>2. Canonical root-relative revved paths (`/assets-rev/...`)<br>3. Manifest source keys (`/assets/...` and external `https://...` keys)<br>4. Both encoded and literal variants of each | Target absolute CDN URL |

### 6.3 Single-Pass Leftmost-Longest Matching + Boundary Guards
1. **Single-pass non-overlapping scan** (in-tree Aho-Corasick automaton over `(const uint8_t *buf, size_t len)` with leftmost-longest resolution):
   - Prevents cascading/double-rewriting if any replacement URL contains another search token as a substring.
   - Automatically prefers longer paths (e.g., `/assets/app.css.map` over `/assets/app.css`).
   - Operates strictly on explicit byte lengths (`size_t`), never NUL-terminated strings, so embedded `0x00` bytes never truncate input or output.
2. **Right-boundary guard** (O(1) lookup via static `uint8_t[256]` table):
   - Reject a match if the byte immediately following it is an asset-path byte: `[A-Za-z0-9._\-/~%]` or `>= 0x80`.
   - Allows `"`, `'`, `` ` ``, `)`, whitespace, `,` (`srcset`), `?` (query), `#` (fragment), `>`, `;`, `}`, EOF — preserving queries (`?v=1`) and fragments (`#icon`) automatically.
3. **Left-boundary guard** (O(1) lookup via static `uint8_t[256]` table; fixes `cdnware`'s lack of left-boundary checks):
   - Reject a match if the byte immediately preceding it is:
     - An asset-path byte: `[A-Za-z0-9._\-/~%]` or `>= 0x80`
     - `:` (prevents matching `/assets/...` inside `https://other.com/assets/...` or `http://...`)
   - Allows: BOF, `"`, `'`, `` ` ``, `(`, whitespace, `,`, `=`, `{`, `[`, or space after `:` (CSS/JSON).
   - *Note for external `https://...` keys*: Left-boundary check applies identically (must not be preceded by an identifier/path byte).
4. **Verbatim preservation**: Files with zero matches retain identical bytes and permissions (zero-copy pass-through to the configured `--link-mode` or skipped in `--in-place` mode).

---

## 7. Output, Atomicity & Multi-Target Fan-Out

### 7.1 Non-Destructive Default (`--out <dir>`)
- Required unless `--in-place` is explicitly set; fails if `--out` overlaps `<inputDir>` (verified via canonicalized `realpath` / device+inode comparison).
- **Atomic staging**: Writes rewritten files and mirrors untouched files (`--link-mode=copy|hardlink|symlink`, default `copy`) into a sibling temporary staging directory (`mkdtemp`), then promotes cleanly to `--out`. Removes all partial staged output on any error.
- **Fast copy / hardlink**: Uses `copy_file_range` (Linux, with portable read/write fallback) for `copy`, `linkat` for `hardlink`, and `symlinkat` for `symlink`. Because binary assets in `assets-rev/` are untouched, `--link-mode=hardlink` lets multi-target fan-out share disk blocks for large media trees while writing independent target-specific copies of rewritten HTML/CSS/JS files.

### 7.2 Explicit In-Place Mode (`--in-place`)
- Rewrites only modified files via sibling temp file (`mkstemp` / `openat` with `O_CREAT | O_EXCL`) + `fchmod` (preserving mode bits) + atomic `renameat`.
- Cannot be combined with `--out`.

### 7.3 Output Manifest (`stdout`)
- Prints deterministic, lexicographically byte-sorted (`qsort`), pretty-printed JSON (`sourceKey -> absoluteFinalURL`) to `stdout` via `yyjson`'s built-in writer (`YYJSON_WRITE_PRETTY`).
- All warnings/diagnostics go to `stderr`.
- Supports `--manifest-out <path>` (written atomically via temp file + rename) and `--dry-run`.

---

## 8. CLI Interface

```text
Usage:
  premap [OPTIONS] <INPUT_DIR>

Input / Manifest:
  --manifest PATH         Path to input JSON manifest, or "-" for stdin (required)
  --match-revved          Also match canonical revved paths in site files

Configuration & Targets:
  --config PATH           Path to config (.toml/.yaml/.yml/.json), or "-" to disable discovery
  --target NAME           Named target profile from config
  --cdn URL               Single-CDN absolute base URL (zero-config mode)
  --path-layout MODE      Override path layout: preserve | flatten | strip_prefix

Output:
  --out DIR               Output directory for rewritten site (default mode)
  --in-place              Rewrite files in place inside INPUT_DIR
  --link-mode MODE        Untouched file strategy for --out: copy (default) | hardlink | symlink
  --manifest-out PATH     Also write output JSON manifest to file
  --dry-run               Validate and print output manifest without writing files

Rewriting & Validation:
  --src-dir DIR           Source assets directory to skip (default: assets)
  --rev-dir DIR           Revved assets directory containing textual assets to rewrite (default: assets-rev)
  --rewrite-ext EXT       Repeatable file extension to rewrite (replaces default list)
  --exclude-dir DIR       Repeatable additional directory to skip
  --allow-http            Permit http:// destination base URLs (for local testing)
  --strict                Fail if any manifest entry is unreferenced or any route is unused
```

### Multi-Target Fan-Out Example
```sh
# 1. Build & revision once with CDN-agnostic relative hashes
cdnware --relative-assets --no-rewrite-site _site > manifest.json

# 2. Fan out to multiple CDN targets (identical filenames, all-absolute URLs)
premap --manifest manifest.json --target prod     --out _site-prod     _site > manifest-prod.json
premap --manifest manifest.json --target dev      --out _site-dev      _site > manifest-dev.json
premap --manifest manifest.json --target failover --out _site-failover _site > manifest-failover.json
```

### Pipe Example
```sh
cdnware --relative-assets --no-rewrite-site _site \
  | premap --manifest - --target prod --out _site-prod _site \
  > _site-prod/cdn-manifest.json
```

---

## 9. Companion Upstream Handoff Spec (`cdnware`)

To make `cdnware` a clean upstream producer for `premap`, add two orthogonal flags (and matching `[cdnware]` config keys) to [`cdnware`](file:///home/reid/src/cdnware):

### 9.1 `--relative-assets` (`relative_assets = true`)
- **Behavior in `writeAsset()`** ([cdnware.go](file:///home/reid/src/cdnware/cdnware.go#L400-L450)):
  - When substituting a selected dependency inside a rewritable asset **before hashing**, emit the canonical relative revved path (`./` + `encodeAssetPath(destRel)` for flat output) instead of `publicURL(r.cdn, ...)` or `r.namespace.CDNBaseURL + ...`.
  - When emitting the manifest entry `r.result[sourceURL]`, emit the canonical root-relative revved path (`/<dest>/<destRel>`) with no CDN origin.
  - Reject combining `--relative-assets` with `--cdn` or shared-project `cdn_base_url` (fail fast so callers don't think CDN prefixing happened).
- **Excluded dependencies**: Relative references to excluded source assets continue to normalize to `/<src>/<rel>` (unchanged).
- **Result**: Every asset hash in `assets-rev/` is 100% independent of any CDN URL or target environment.

### 9.2 `--no-rewrite-site` (`no_rewrite_site = true`)
- **Behavior in `run()`** ([external.go](file:///home/reid/src/cdnware/external.go#L873-L885)):
  - Skips `useman(...)` completely so non-asset site files (`index.html`, etc.) remain completely untouched.
  - When `external_hosts` or `google_fonts` are enabled:
    - Still downloads and stages managed assets into `<src>/lib/.cdnware/`, revisions them into `<dest>/`, and includes both `remoteHTTPSURL -> /<dest>/<flat-hash>` and `/<src>/lib/.cdnware/... -> /<dest>/<flat-hash>` in the emitted JSON manifest.
    - Inside revved CSS/HTML assets, rewrites external references to their canonical relative `./<flat-hash>` (when combined with `--relative-assets`).
    - Skips rewriting non-asset site files in `external.finish()` so `<inputDir>` stays clean and immutable for `premap`.
- **Backward compatibility**: Both flags default to `false`; existing standalone and shared-project `cdnware` workflows remain 100% unchanged.

---

## 10. C Implementation, Architecture, Security & Quality Requirements

### 10.1 Language, Toolchain & Build
- **Standard**: ISO **C17** (`-std=c17`) targeting POSIX.1-2008 (`_POSIX_C_SOURCE=200809L`).
- **Compiler**: **Clang** primary (`CC ?= clang`), GCC-compatible.
- **Warning discipline**: `-Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -Wstrict-prototypes -Wformat=2 -Wundef`.
- **Build system**: Self-contained `Makefile` with targets for `release`, `debug`, `test`, `asan`, `tsan`, `fuzz`, and `static` (static musl build on Linux producing a single zero-dependency executable).
- **Hardening (release builds)**: `-O2 -D_FORTIFY_SOURCE=2 -fstack-protector-strong -fPIE` with `-Wl,-z,relro,-z,now` on Linux.

### 10.2 Module Layout & Vendored Dependencies
All third-party C dependencies are small, permissively licensed, audited, and vendored in-tree under `third_party/` so offline builds require zero package managers or network fetches. Existing C libraries are reused for parsing, serialization, hash maps, path manipulation, CLI options, and unit testing; only `premap`'s domain-specific core stays in-tree:

```text
premap/
├── Makefile
├── include/premap.h            # Clean public C API (prepares for v2 libpremap SDK)
├── src/
│   ├── main.c                  # CLI parsing (optparse) & orchestration
│   ├── arena.c / arena.h       # Region/arena allocator & checked byte buffers (pm_buf_t, pm_slice_t)
│   ├── manifest.c              # Strict manifest validation & sorted-key emission (backed by yyjson + stb_ds)
│   ├── config.c                # Unified strict schema loader (.toml/.yaml/.yml/.json) with redacted errors
│   ├── url.c                   # Strict base_url validation, path layouts & RFC 3986 %HH encoding (paths via cwalk)
│   ├── glob.c                  # In-tree case-insensitive doublestar matcher (*, **, ?, [abc], {a,b})
│   ├── scanner.c               # Single-pass Aho-Corasick automaton + O(1) left/right boundary guards
│   ├── fs_ops.c                # openat/O_NOFOLLOW tree walker, staging, hardlink/copy/atomic rename
│   └── worker.c                # Lock-free atomic-index pthread worker loop with per-worker scratch buffers
├── third_party/
│   ├── yyjson/                 # Fast, strict C JSON parser & pretty-printing writer (MIT)
│   ├── tomlc17/                # Maintained C TOML 1.0 parser (MIT)
│   ├── libyaml/                # Minimal C YAML 1.1/1.2 event parser (MIT)
│   ├── stb_ds/                 # Single-header hash maps & dynamic arrays (MIT / Public Domain)
│   ├── cwalk/                  # Single-file path normalization, joining & relative paths (MIT)
│   ├── optparse/               # Single-header portable GNU-style CLI flag parser (Unlicense)
│   └── utest/                  # Single-header C unit test harness (Unlicense)
└── tests/
    ├── unit/                   # utest.h unit suites (URL, glob, scanner, config redaction, manifest)
    ├── integration/            # End-to-end CLI & cdnware pipe contract tests
    └── fuzz/                   # Clang libFuzzer targets (scanner, manifest, config, url, glob)
```

**Why the remaining in-tree modules are written directly in C:**
- **`scanner.c`**: Standard C Aho-Corasick libraries are either heavy C++ builds (`Vectorscan`), LGPL (`multifast`), or lack leftmost-longest non-overlapping resolution with rejected-boundary fallback; an arena-backed automaton is ~300 LOC.
- **`glob.c`**: POSIX `fnmatch(3)` lacks `**` and `{a,b}`, and existing C `wildmatch` ports carry GPLv2 terms or omit brace expansion; porting `doublestar` semantics in-tree with bounded recursion is ~200 LOC.
- **`url.c` & `fs_ops.c`**: Strict `base_url` constraints, `cdnware`-compatible RFC 3986 `%HH` encoding (ported directly from `cdnware`'s encoding table and test vectors), and `openat`/`O_NOFOLLOW` TOCTOU-resistant staging are small and security-critical.
- **`worker.c`**: Because the discovered file list is immutable before scanning begins, a C11 `<stdatomic.h>` `atomic_fetch_add` work index across `N` `pthread` workers is ~40 LOC with zero queue mutexes.

### 10.3 Memory Safety & Data Representation
- **Arena allocation & hash maps**: Immutable run-lifetime structures (parsed config, manifest entries, resolved URLs, Aho-Corasick trie/failure tables) are allocated from arenas and freed wholesale on exit. Lookup tables (duplicate manifest key detection, flatten-collision checks, destination lookup, per-directory revved automata cache) use vendored `stb_ds.h` hash maps instead of custom hash tables.
- **Explicit byte slices**: All file payloads, tokens, and URLs use length-delimited structs (`typedef struct { const uint8_t *ptr; size_t len; } pm_slice_t;`), guaranteeing binary safety and preventing NUL-truncation bugs.
- **Checked arithmetic & bounded I/O**: All buffer growths and allocation size calculations use overflow-checked math (`__builtin_add_overflow` / `__builtin_mul_overflow`). Unbounded string APIs (`strcpy`, `strcat`, `sprintf`, `gets`) are forbidden.
- **Sanitizers & Fuzzing**:
  - Full unit + integration test suite must pass with zero diagnostics under **Clang AddressSanitizer + UndefinedBehaviorSanitizer** (`-fsanitize=address,undefined -fno-omit-frame-pointer`).
  - Worker pool concurrency tests must pass under **Clang ThreadSanitizer** (`-fsanitize=thread`).
  - **libFuzzer** (`-fsanitize=fuzzer,address,undefined`) harnesses cover the Aho-Corasick scanner, JSON manifest parser, TOML/YAML/JSON config loader, `base_url` validator, and `doublestar` glob matcher.

### 10.4 Concurrency & Performance
- **Lock-free parallel worker loop**: Fixed `pthread` workers (defaulting to `sysconf(_SC_NPROCESSORS_ONLN)`) claim jobs from the immutable discovered file array via C11 `atomic_fetch_add` and scan concurrently against the read-only compiled Aho-Corasick automaton with zero locks during scanning.
- **Per-worker scratch buffers**: Each worker owns a reusable `pm_buf_t` for file reads and rewritten outputs, avoiding cross-thread heap contention.
- **Per-directory relative automata**: For revved textual assets inside nested `rev_dir` subdirectories, automata are keyed by directory relative to `rev_dir` via `stb_ds.h` (in the common flat layout, a single shared revved-asset automaton serves all revved textual assets).
- **Performance target**: Single-pass multi-pattern scanning across a 10,000-file site with 5,000 manifest entries completes in **< 1 second** with low peak RSS.

### 10.5 Security & Filesystem Safety
- **Strictly offline**: No socket, TLS, or HTTP headers/libraries linked into the binary.
- **Zero ambient secret access**: Never calls `getenv()` for credentials/tokens and never opens files outside explicit CLI/config paths.
- **TOCTOU-resistant path safety**: Uses directory-descriptor-relative POSIX APIs (`openat`, `fstatat`, `unlinkat`, `renameat`, `O_NOFOLLOW`, `O_DIRECTORY`) to reject `..` traversal and symlinks escaping `<inputDir>` or `--out`.
- **Redacted diagnostics**: Config parser errors emit only file path, line/column, key path, and violation category — never raw values.
- **Determinism**: Manifest keys sorted lexicographically by raw UTF-8 byte order; rule evaluation and strict-mode diagnostics aggregated deterministically independent of worker completion order.

---

## 11. Acceptance Criteria & Test Matrix

1. **Identical Filename Hashes Across CDNs**: One `cdnware --relative-assets --no-rewrite-site` output fanned out by `premap` to `prod`, `dev`, and `failover` produces:
   - Identical filenames inside `assets-rev/` across all three targets.
   - Byte-identical binary assets across all three targets.
   - Target-specific **absolute** URLs inside every HTML, CSS, JS, JSON, SVG, and webmanifest file (both site files and revved textual assets).
2. **Cross-CDN Intra-Asset Proof**: `app.1f81c53a.css` routed to `https://cdn.example.com/prod/` referencing `hero.e15d28a4.webp` routed to `https://media.example.com/prod/` contains `url("https://media.example.com/prod/hero.e15d28a4.webp")` verbatim, with filename `app.1f81c53a.css` unchanged.
3. **Left & Right Boundary Guard Suite**:
   - Rewrites: `"..."`, `'...'`, `` `...` ``, `url(...)`, `url('./hero.e15d28a4.webp')`, `srcset` lists, `?query`, `#fragment`, UTF-8 & percent-encoded filenames (`é 100%+#.svg`).
   - Preserves untouched: `https://other.com/assets/app.js`, `/prefix/assets/app.js`, `/assets/app.js.map` (when only `/assets/app.js` is in manifest).
   - Single-pass immunity: Replacement URLs containing source substrings never get double-rewritten.
4. **URL Validation & Redaction Suite**: Invalid `base_url` values rejected without leaking unrelated config strings.
5. **Atomicity Suite**: Mid-run failure leaves zero partial files in `--out` and zero mutations in `<inputDir>`.
6. **End-to-End Pipe Contract Test**: `cdnware --relative-assets --no-rewrite-site _site | premap --manifest - --target prod --out _site-prod _site` verified with both local and external (`external_hosts` / `google_fonts`) assets.
7. **Binary-Safety & Symlink-Escape Suite**: Files containing embedded `0x00` bytes are handled without truncation; symlinks pointing outside `<inputDir>` or `--out` and `..` path segments are rejected via `openat`/`O_NOFOLLOW`.
8. **Memory, Concurrency & Fuzz Safety**: Full test suite passes cleanly under Clang ASan, UBSan, and TSan with zero leaks or data races; libFuzzer smoke runs on scanner, manifest, config, URL, and glob harnesses complete with zero crashes.

---

## 12. Future Roadmap (v2+)

- **Image/Media Transform CDN Adapters**: Configurable URL templates for Cloudflare Images, Imgix, Cloudinary (e.g., `/cdn-cgi/image/format=auto,width={w}/{path}`) and responsive `srcset` expansion.
- **Unrevved Asset Origin Rewriting**: Optional rule to rewrite excluded local paths (`/assets/app.css.map`) to an absolute `unrevved_origin` URL.
- **Embeddable C Library / SDK (`libpremap`)**: Package `include/premap.h` and `libpremap.a` / `libpremap.so` with a stable C ABI so Go (`cgo`), Rust (`FFI`), Python, Node.js, or other native tools can embed the manifest resolver and single-pass byte scanner directly.
