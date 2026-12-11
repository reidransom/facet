# facet

`facet` is a fast, offline, zero-dependency C17 CLI tool for rewriting static site asset references to absolute CDN URLs using a revision manifest.

It decouples URL rewriting from upstream asset revisioning (such as `cdnware`): upstream hashing runs once using canonical relative intra-asset references, and `facet` fans the resulting immutable site directory out to one or more environments or CDNs with absolute URLs while preserving identical revved filenames across every target.

## Install

### Prebuilt binaries

The release matrix targets these OS and CPU combinations:

| OS | CPU | Archive |
| --- | --- | --- |
| Linux | x86-64 (v1, v2, v3), ARM64, ARMv5, ARMv6, ARMv7, RISC-V 64 | `.tar.gz` |
| macOS 13 or newer | x86-64 (v1, v2, v3), ARM64 | `.tar.gz` |
| Windows | x86-64 (v1, v2, v3), ARM64 | `.zip` |

Use mise's GitHub backend. To select an exact CPU variant, specify the archive pattern for your OS and architecture; for example, on a Linux machine supporting x86-64-v3:

```sh
mise use --global 'github:reidransom/facet[asset_pattern=facet-*-linux-x86_64_v3.tar.gz]@latest'
```

Choose v1 when unsure of the x86-64 CPU level. Check the assets on the [release](https://github.com/reidransom/facet/releases) before pinning a version: older releases only include Linux amd64.

To build an archive locally with mise, select a platform and CPU explicitly:

```sh
FACET_PLATFORM=windows FACET_ARCH=arm64 mise run package
```

The archive is written to `dist/`. Platform names are `linux`, `macos`, and `windows`; architecture names are `x86_64_v1`, `x86_64_v2`, `x86_64_v3`, `arm64`, `armv5`, `armv6`, `armv7`, and `riscv64`, in the combinations above.

### Build from Source

All third-party C libraries are vendored under `third_party/`. From a Linux checkout with [mise](https://mise.jdx.dev/) installed:

```bash
git clone https://github.com/reidransom/facet.git
cd facet
mise trust
mise install
mise run build
install -m 0755 facet /usr/local/bin/facet
```

To build with GCC instead of Clang, or produce a fully static musl binary:

```bash
CC=gcc mise run build
# or
mise run static
```

Override the embedded `--version` string with `VERSION=0.1.0 mise run build`.

## Usage

```text
facet [OPTIONS] <INPUT_DIR>
```

You must supply `--manifest <PATH|->` and one output mode (`--out`, `--in-place`, or `--dry-run`). On success, `facet` prints a deterministic, UTF-8 byte-sorted output JSON manifest (`sourceKey -> targetAbsoluteURL`) to `stdout` unless `-q` / `--quiet` is passed.

### Quick Start

**Zero-config single CDN:**

```bash
facet --config - \
  --cdn https://cdn.example.com/assets/ \
  --manifest manifest.json \
  --out _site-prod \
  _site > manifest-prod.json
```

**Piping a manifest from `stdin` (e.g., from `cdnware`):**

```bash
cdnware --relative-assets --no-rewrite-site _site \
  | facet --manifest - --target prod --out _site-prod _site > manifest-prod.json
```

**Multi-target fan-out from one build:**

```bash
facet --manifest manifest.json --target prod --link-mode hardlink --strict --out _site-prod _site > manifest-prod.json
facet --manifest manifest.json --target dev --strict --out _site-dev _site > manifest-dev.json
```

### Input Manifest Format

The input manifest is a flat JSON object mapping source keys (local root-relative `/...` paths or external `https://...` URLs) to canonical revved paths (root-relative or relative, no scheme/query/fragment or `..`):

```json
{
  "/assets/css/app.css": "/assets-rev/app.1f81c53a.css",
  "/assets/images/hero.webp": "/assets-rev/hero.e15d28a4.webp",
  "https://fonts.googleapis.com/css2?family=Inter": "/assets-rev/7b9ce1.a2b3c4d5.css"
}
```

### Configuration

When neither `--config` nor `--project` is given, `facet` searches the current working directory in priority order:

1. `facet.toml`
2. `facet.yaml`
3. `facet.yml`
4. `facet.json`
5. `project.toml`

Pass `--config -` to disable auto-discovery. Configuration precedence is:

```text
CLI flags > selected target profile > top-level config > built-in defaults
```

#### `facet.toml` (also supports YAML and JSON)

```toml
src_dir = "assets"
rev_dir = "assets-rev"
default_destination = "static"

# Optional: override default rewritten file extensions
# rewrite_extensions = [".css", ".html", ".js", ".json", ".mjs", ".svg", ".toml", ".webmanifest", ".xml"]

[destinations.static]
base_url = "https://cdn.example.com/site/prod/assets-rev/"
path_layout = "flatten"         # preserve | flatten | strip_prefix
encode_paths = true             # RFC 3986 uppercase %HH encoding (default: true)

[destinations.media]
base_url = "https://media.example.com/site/prod/"
path_layout = "strip_prefix"
strip_prefix = "/assets-rev/"

[[routes]]
match = ["**/*.webp", "**/*.png", "**/*.jpg", "**/*.jpeg"]
destination = "media"

[targets.prod]
[targets.prod.destinations.static]
base_url = "https://cdn.example.com/site/prod/assets-rev/"
[targets.prod.destinations.media]
base_url = "https://media.example.com/site/prod/"

[targets.dev]
[targets.dev.destinations.static]
base_url = "https://cdn-dev.example.com/site/dev/assets-rev/"
[targets.dev.destinations.media]
base_url = "https://media-dev.example.com/site/dev/"
```

- **Path layouts**:
  - `preserve`: keeps the normalized relative revved path (e.g., `assets-rev/app.1f81c53a.css`).
  - `flatten`: uses the basename only (`app.1f81c53a.css`); fails if two distinct revved paths collide on the same destination.
  - `strip_prefix`: strips `strip_prefix` (e.g., `/assets-rev/`) and keeps the remainder; fails if a routed asset does not match the prefix.
- **Routes**: evaluated in order (first match wins) using case-insensitive doublestar globs (`*`, `**`, `?`, `[abc]`, `{a,b}`) against the manifest source key. Unmatched entries use `default_destination`.
- **Targets**: isolated profiles selected with `--target <NAME>`. Destination `base_url` values must use `https://` unless `--allow-http` (or `allow_http = true`) is set.

#### Shared `project.toml`

`facet` can also read a shared `project.toml` (auto-discovered as a fallback, or passed explicitly via `--project PATH`):

```toml
[cdnware]
src = "assets"
dest = "assets-rev"

[takeoff.default]
cdn_base_url = "https://cdn.example.com/site/prod/assets-rev/"

[takeoff.dev]
cdn_base_url = "https://cdn.example.com/site/dev/assets-rev/"
```

Without `--target`, `[takeoff.default]` is selected; `--target dev` selects `[takeoff.dev]`. An optional `[facet]` table can provide additional `facet` settings. Unrelated tables in `project.toml` are ignored, and config error messages never echo raw config values.

### CLI Options

| Option | Description |
| --- | --- |
| `--manifest PATH` | Input JSON manifest file path, or `-` for `stdin` (required). |
| `--match-revved` | Also match canonical revved paths (`/assets-rev/...`) in site files. |
| `--config PATH` | Config file path (`.toml`, `.yaml`, `.yml`, `.json`), or `-` to disable discovery. |
| `--project PATH` | Path to a shared `project.toml` (cannot be combined with `--config`). |
| `--target NAME` | Named target profile from config or `project.toml`. |
| `--cdn URL` | Single-CDN absolute base URL for zero-config mode. |
| `--path-layout MODE` | Override path layout: `preserve`, `flatten`, or `strip_prefix`. |
| `--out DIR` | Write rewritten site atomically to `DIR`. |
| `--in-place` | Rewrite matching files in place inside `<INPUT_DIR>`. |
| `--link-mode MODE` | Strategy for untouched files with `--out`: `copy` (default), `hardlink`, or `symlink`. |
| `--manifest-out PATH` | Also write the output JSON manifest atomically to `PATH`. |
| `--dry-run` | Validate config/manifest (and `--strict` checks) and print output manifest without writing files. |
| `-q`, `--quiet` | Suppress writing the output JSON manifest to `stdout` (still writes `--manifest-out` and `stderr` errors). |
| `--src-dir DIR` | Source assets directory to skip (default: `assets`). |
| `--rev-dir DIR` | Revved assets directory whose textual assets are rewritten (default: `assets-rev`). |
| `--rewrite-ext EXT` | Repeatable extension to rewrite; replaces the built-in default list. |
| `--exclude-dir DIR` | Repeatable additional directory to skip (mirrored untouched in `--out`). |
| `--allow-http` | Allow `http://` destination `base_url` values (for local testing). |
| `--strict` | Fail before writing if any manifest entry is unreferenced or any route is unused. |
| `-h`, `--help` | Show help message and exit. |
| `-V`, `--version` | Show version string and exit. |

Default rewritten extensions: `.css`, `.html`, `.js`, `.json`, `.mjs`, `.svg`, `.toml`, `.webmanifest`, `.xml`.

### Exit Codes

- `0`: Success.
- `1`: Runtime, validation, I/O, safety, or `--strict` error.
- `2`: CLI usage error (invalid or missing flags/arguments).

## Development

### Prerequisites

- Use `mise install` to provision the project's build tools.
- The build needs Linux C development headers and POSIX threads. Integration tests use Bash.
- For `CC=gcc`, install GCC. Static builds use `musl-gcc` if available, otherwise the mise-provided Zig compiler.

### Project Layout

```text
include/facet.h       Version, exit codes, and status enums
src/
  main.c               CLI argument parsing and pipeline orchestration
  arena.{h,c}          Arena allocator, growable byte buffer, error formatting
  url.{h,c}            Strict URL validation, RFC 3986 encoding, path layout transforms
  glob.{h,c}           Bounded doublestar glob matcher
  manifest.{h,c}       Strict JSON manifest parser and deterministic emitter
  config.{h,c}         TOML/YAML/JSON & project.toml loader, target resolution, redaction
  scanner.{h,c}        Single-pass Aho-Corasick byte scanner with boundary guards
  fs_ops.{h,c}         TOCTOU-resistant tree discovery and atomic staging/commits
  worker.{h,c}         Multithreaded rewrite worker pool
tests/
  unit/                C unit tests (utest.h)
  integration/         End-to-end Bash test suites
  fuzz/                libFuzzer harnesses (url, glob, manifest, config, scanner)
third_party/           Vendored C libraries (yyjson, tomlc17, libyaml, stb_ds, cwalk, optparse, utest)
```

### Building & Testing

Project sources compile as strict C17 (`-Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -Wstrict-prototypes -Wformat=2 -Wundef`).

| Target | Command | Description |
| --- | --- | --- |
| Release | `mise run build` | Hardened `-O2` PIE binary (`./facet`). |
| Debug | `mise run debug` | Unoptimized `-O0 -g3` binary copied to `./facet`. |
| Static | `mise run static` | Fully static musl binary copied to `./facet`. |
| Test | `mise run test` | Builds and runs all unit tests and integration suites. |
| GCC test | `CC=gcc BUILD_DIR=build/gcc mise run test` | Runs the test suite under GCC. |
| ASan + UBSan | `mise run asan` | Runs unit and integration suites under AddressSanitizer and UndefinedBehaviorSanitizer. |
| TSan | `mise run tsan` | Runs unit and integration suites under ThreadSanitizer. |
| Fuzz | `mise run fuzz` | Builds all libFuzzer harnesses under `build/fuzz/`. |
| Clean | `mise run clean` | Removes `build/` and `./facet`. |

**Running a single test or fuzzer:**

```bash
# Single unit test (after `mise run test`)
./build/test/unit/test_scanner

# Single integration test
FACET_BIN=./build/test/facet bash tests/integration/test_fanout.sh

# Smoke-run a libFuzzer harness (after `mise run fuzz`)
./build/fuzz/fuzz_scanner -runs=1000
```

### CI & Releases

The GitHub Actions [CI workflow](../.github/workflows/ci.yml) checks pushes and pull requests to `main`:
- Unit and integration tests under both `clang` and `gcc`
- `mise run asan`, `mise run tsan`, and smoke-fuzzing of every target in `build/fuzz/fuzz_*`
- Hardened release build and fully static `musl` binary verification

On a version tag, CI packages the release binaries and publishes the platform archives and `SHA256SUMS` to GitHub Releases. The baseline Linux x86-64 archive is also available under the original `linux-amd64` name.
