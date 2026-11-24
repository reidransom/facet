#!/usr/bin/env bash
set -euo pipefail

PREMAP="${PREMAP_BIN:-./premap}"
TMPDIR="$(mktemp -d)"
trap 'rm -rf "$TMPDIR"' EXIT

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

assert_contains() {
    local file="$1"
    local needle="$2"
    if ! grep -Fq -- "$needle" "$file"; then
        echo "Expected '$needle' in $file, got:" >&2
        cat "$file" >&2
        fail "missing expected substring '$needle' in $file"
    fi
}

# ---------------------------------------------------------------------------
# Part 1: Pipe contract (--manifest -), external https:// keys, --manifest-out (Criterion 6)
# ---------------------------------------------------------------------------
SITE="$TMPDIR/site"
mkdir -p "$SITE/assets-rev"

cat >"$SITE/index.html" <<'EOF'
<!doctype html>
<link rel="stylesheet" href="https://fonts.googleapis.com/css2?family=Inter">
<link rel="stylesheet" href="/assets/css/app.css">
<a href="https://other.com/https://fonts.googleapis.com/css2?family=Inter">keep-nested</a>
EOF

cat >"$SITE/assets-rev/app.1f81c53a.css" <<'EOF'
@import "https://fonts.googleapis.com/css2?family=Inter";
.hero { background: url("./hero.e15d28a4.webp"); }
EOF
printf 'WEBP_DATA' >"$SITE/assets-rev/hero.e15d28a4.webp"
printf '/* inter font css */' >"$SITE/assets-rev/7b9ce1.a2b3c4d5.css"

cat >"$TMPDIR/pipe-manifest.json" <<'EOF'
{
  "https://fonts.googleapis.com/css2?family=Inter": "/assets-rev/7b9ce1.a2b3c4d5.css",
  "/assets/images/hero.webp": "/assets-rev/hero.e15d28a4.webp",
  "/assets/css/app.css": "/assets-rev/app.1f81c53a.css"
}
EOF

cat >"$TMPDIR/pipe.toml" <<'EOF'
default_destination = "static"
[destinations.static]
base_url = "https://cdn.example.com/prod/"
path_layout = "flatten"
[destinations.media]
base_url = "https://media.example.com/prod/"
path_layout = "flatten"
[[routes]]
match = ["**/*.webp"]
destination = "media"
[targets.prod]
[targets.prod.destinations.static]
base_url = "https://cdn.example.com/prod/"
[targets.prod.destinations.media]
base_url = "https://media.example.com/prod/"
EOF

cat "$TMPDIR/pipe-manifest.json" \
    | "$PREMAP" --config "$TMPDIR/pipe.toml" --manifest - --target prod --strict \
        --out "$TMPDIR/out-pipe" --manifest-out "$TMPDIR/out-pipe-manifest.json" "$SITE" \
    >"$TMPDIR/stdout-pipe-manifest.json"

diff -u "$TMPDIR/stdout-pipe-manifest.json" "$TMPDIR/out-pipe-manifest.json"
assert_contains "$TMPDIR/out-pipe/index.html" 'href="https://cdn.example.com/prod/7b9ce1.a2b3c4d5.css"'
assert_contains "$TMPDIR/out-pipe/index.html" 'href="https://cdn.example.com/prod/app.1f81c53a.css"'
assert_contains "$TMPDIR/out-pipe/index.html" 'href="https://other.com/https://fonts.googleapis.com/css2?family=Inter"'
assert_contains "$TMPDIR/out-pipe/assets-rev/app.1f81c53a.css" '@import "https://cdn.example.com/prod/7b9ce1.a2b3c4d5.css";'
assert_contains "$TMPDIR/out-pipe/assets-rev/app.1f81c53a.css" 'url("https://media.example.com/prod/hero.e15d28a4.webp")'

# ---------------------------------------------------------------------------
# Part 2: --dry-run, --cdn zero-config, --allow-http
# ---------------------------------------------------------------------------
cat "$TMPDIR/pipe-manifest.json" \
    | "$PREMAP" --config "$TMPDIR/pipe.toml" --manifest - --target prod --strict \
        --dry-run --out "$TMPDIR/out-dry" --manifest-out "$TMPDIR/dry-manifest.json" "$SITE" \
    >"$TMPDIR/stdout-dry.json"

[ ! -e "$TMPDIR/out-dry" ] || fail "--dry-run must not create --out"
[ ! -e "$TMPDIR/dry-manifest.json" ] || fail "--dry-run must not create --manifest-out"
diff -u "$TMPDIR/stdout-pipe-manifest.json" "$TMPDIR/stdout-dry.json"

# --cdn zero-config with --allow-http
"$PREMAP" --config - --cdn http://127.0.0.1:8080/static/ --allow-http \
    --manifest "$TMPDIR/pipe-manifest.json" --out "$TMPDIR/out-http" "$SITE" \
    >"$TMPDIR/http-manifest.json"
assert_contains "$TMPDIR/out-http/index.html" 'href="http://127.0.0.1:8080/static/app.1f81c53a.css"'

# ---------------------------------------------------------------------------
# Part 3: Binary-safety with embedded 0x00 bytes (Criterion 7)
# ---------------------------------------------------------------------------
BIN_SITE="$TMPDIR/bin-site"
mkdir -p "$BIN_SITE/assets-rev"

# Rewritten JS file containing embedded NUL bytes BEFORE and AFTER the rewritten tokens
printf 'const a = "/assets/css/app.css";\x00\x01\x02const b = "/assets/images/hero.webp";\x00END' >"$BIN_SITE/nul.js"
printf 'RAW\x00BIN\x00\xff\xfe\x00DATA' >"$BIN_SITE/assets-rev/hero.e15d28a4.webp"
printf 'body{}' >"$BIN_SITE/assets-rev/app.1f81c53a.css"

cat >"$TMPDIR/bin-manifest.json" <<'EOF'
{
  "/assets/css/app.css": "/assets-rev/app.1f81c53a.css",
  "/assets/images/hero.webp": "/assets-rev/hero.e15d28a4.webp"
}
EOF

"$PREMAP" --config - --cdn https://cdn.example.com/bin/ \
    --manifest "$TMPDIR/bin-manifest.json" --out "$TMPDIR/out-bin" "$BIN_SITE" \
    >"$TMPDIR/bin-out-manifest.json"

printf 'const a = "https://cdn.example.com/bin/app.1f81c53a.css";\x00\x01\x02const b = "https://cdn.example.com/bin/hero.e15d28a4.webp";\x00END' >"$TMPDIR/expected-nul.js"
cmp "$TMPDIR/expected-nul.js" "$TMPDIR/out-bin/nul.js"
cmp "$BIN_SITE/assets-rev/hero.e15d28a4.webp" "$TMPDIR/out-bin/assets-rev/hero.e15d28a4.webp"

# ---------------------------------------------------------------------------
# Part 4: Symlink-escape & traversal rejection (Criterion 7)
# ---------------------------------------------------------------------------
printf 'OUTSIDE_SECRET\n' >"$TMPDIR/outside.txt"

ESC_SITE="$TMPDIR/esc-site"
mkdir -p "$ESC_SITE/assets-rev"
printf '<link href="/assets/css/app.css">' >"$ESC_SITE/index.html"
ln -s "$TMPDIR/outside.txt" "$ESC_SITE/escape-link.html"

rc=0
"$PREMAP" --config - --cdn https://cdn.example.com/s/ \
    --manifest "$TMPDIR/bin-manifest.json" --out "$TMPDIR/out-esc" "$ESC_SITE" \
    >"$TMPDIR/esc.out" 2>"$TMPDIR/esc.err" || rc=$?
[ "$rc" -eq 1 ] || fail "expected exit 1 on escaping symlink, got $rc"
[ ! -e "$TMPDIR/out-esc" ] || fail "escaping symlink run must not create --out"

# Relative .. symlink escape
ESC_SITE2="$TMPDIR/esc-site2"
mkdir -p "$ESC_SITE2/sub"
ln -s "../../outside.txt" "$ESC_SITE2/sub/rel-escape.html"
rc=0
"$PREMAP" --config - --cdn https://cdn.example.com/s/ \
    --manifest "$TMPDIR/bin-manifest.json" --out "$TMPDIR/out-esc2" "$ESC_SITE2" \
    >"$TMPDIR/esc2.out" 2>"$TMPDIR/esc2.err" || rc=$?
[ "$rc" -eq 1 ] || fail "expected exit 1 on relative .. escaping symlink, got $rc"
[ ! -e "$TMPDIR/out-esc2" ] || fail "relative escaping symlink run must not create --out"

# --out pointing to a symlink rejected
ln -s "$TMPDIR/out-bin" "$TMPDIR/out-symlink"
rc=0
"$PREMAP" --config - --cdn https://cdn.example.com/s/ \
    --manifest "$TMPDIR/bin-manifest.json" --out "$TMPDIR/out-symlink" "$BIN_SITE" \
    >"$TMPDIR/symout.out" 2>"$TMPDIR/symout.err" || rc=$?
[ "$rc" -eq 1 ] || fail "expected exit 1 when --out is a symlink, got $rc"

# Manifest with ".." path segment rejected
cat >"$TMPDIR/bad-traversal-manifest.json" <<'EOF'
{
  "/assets/../etc/passwd": "/assets-rev/a.css"
}
EOF
rc=0
"$PREMAP" --config - --cdn https://cdn.example.com/s/ \
    --manifest "$TMPDIR/bad-traversal-manifest.json" --dry-run "$BIN_SITE" \
    >"$TMPDIR/trav.out" 2>"$TMPDIR/trav.err" || rc=$?
[ "$rc" -eq 1 ] || fail "expected exit 1 on manifest .. traversal, got $rc"

echo "PASS: test_pipe_and_safety.sh"
