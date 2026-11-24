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

assert_not_contains() {
    local file="$1"
    local needle="$2"
    if grep -Fq -- "$needle" "$file"; then
        echo "Did not expect '$needle' in $file, got:" >&2
        cat "$file" >&2
        fail "unexpected substring '$needle' in $file"
    fi
}

SITE="$TMPDIR/_site"
mkdir -p "$SITE/assets/css" "$SITE/assets/images" "$SITE/assets-rev" "$SITE/extra-skip"

# Source assets (never rewritten)
cat >"$SITE/assets/css/app.css" <<'EOF'
body { background: url("/assets/images/hero.webp"); }
EOF
printf '\x89PNG\r\n\x1a\nSOURCE_HERO_BYTES\x00\xff\xfe' >"$SITE/assets/images/hero.webp"

# Excluded dir (never rewritten, mirrored untouched)
cat >"$SITE/extra-skip/ignored.html" <<'EOF'
<link href="/assets/css/app.css">
EOF

# Revved assets (canonical relative refs for hashing)
cat >"$SITE/assets-rev/app.1f81c53a.css" <<'EOF'
@font-face { src: url("./font.aabbccdd.woff2") format("woff2"); }
.hero { background-image: url("./hero.e15d28a4.webp"); }
EOF

cat >"$SITE/assets-rev/bundle.99887766.js" <<'EOF'
export const img = "/assets/images/hero.webp";
export const load = () => import("./chunk.11223344.mjs");
EOF

cat >"$SITE/assets-rev/chunk.11223344.mjs" <<'EOF'
export const ok = true;
EOF

printf 'RIFF\x00\x01\x02WEBP_BINARY_PAYLOAD\xff\x00\xaa\xbb' >"$SITE/assets-rev/hero.e15d28a4.webp"
printf 'wOF2\x00\x01\x00FONT_BINARY_PAYLOAD\x00\xde\xad\xbe\xef' >"$SITE/assets-rev/font.aabbccdd.woff2"

# Site textual files covering HTML, JS, MJS, JSON, SVG, webmanifest, XML, TOML
cat >"$SITE/index.html" <<'EOF'
<!doctype html>
<link rel="stylesheet" href="/assets/css/app.css">
<script type="module" src="/assets/js/bundle.js"></script>
<img src="/assets/images/hero.webp">
EOF

cat >"$SITE/app.js" <<'EOF'
const style = "/assets/css/app.css";
EOF

cat >"$SITE/mod.mjs" <<'EOF'
export const fontUrl = "/assets/fonts/font.woff2";
EOF

cat >"$SITE/data.json" <<'EOF'
{"hero": "/assets/images/hero.webp", "css": "/assets/css/app.css"}
EOF

cat >"$SITE/icon.svg" <<'EOF'
<svg xmlns="http://www.w3.org/2000/svg"><image href="/assets/images/hero.webp"/></svg>
EOF

cat >"$SITE/site.webmanifest" <<'EOF'
{"icons":[{"src":"/assets/images/hero.webp","sizes":"512x512"}]}
EOF

cat >"$SITE/feed.xml" <<'EOF'
<feed><icon>/assets/images/hero.webp</icon></feed>
EOF

cat >"$SITE/config.toml" <<'EOF'
stylesheet = "/assets/css/app.css"
EOF

chmod 0755 "$SITE/index.html"

# Canonical manifest
cat >"$TMPDIR/manifest.json" <<'EOF'
{
  "/assets/images/hero.webp": "/assets-rev/hero.e15d28a4.webp",
  "/assets/css/app.css": "/assets-rev/app.1f81c53a.css",
  "/assets/fonts/font.woff2": "/assets-rev/font.aabbccdd.woff2",
  "/assets/js/bundle.js": "/assets-rev/bundle.99887766.js",
  "/assets/js/chunk.mjs": "/assets-rev/chunk.11223344.mjs"
}
EOF

# Multi-target config (TOML)
cat >"$TMPDIR/premap.toml" <<'EOF'
src_dir = "assets"
rev_dir = "assets-rev"
default_destination = "static"

[destinations.static]
base_url = "https://cdn.example.com/site/prod/assets-rev/"
path_layout = "flatten"
encode_paths = true

[destinations.media]
base_url = "https://media.example.com/site/prod/"
path_layout = "strip_prefix"
strip_prefix = "/assets-rev/"
encode_paths = true

[destinations.primary_origin]
base_url = "https://www.example.com/assets-rev/"
path_layout = "strip_prefix"
strip_prefix = "/assets-rev/"
encode_paths = true

[[routes]]
match = ["**/*.webp", "**/*.png"]
destination = "media"

[[routes]]
match = ["**/*.woff2"]
destination = "primary_origin"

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
EOF

# Record input checksums before fan-out
(cd "$SITE" && find . -type f | sort | xargs sha256sum) >"$TMPDIR/site-before.sha256"

# Fan out to prod (with hardlink + strict), dev, and failover
"$PREMAP" --config "$TMPDIR/premap.toml" --manifest "$TMPDIR/manifest.json" \
    --target prod --link-mode hardlink --exclude-dir extra-skip --strict \
    --out "$TMPDIR/_site-prod" "$SITE" >"$TMPDIR/manifest-prod.json"

"$PREMAP" --config "$TMPDIR/premap.toml" --manifest "$TMPDIR/manifest.json" \
    --target dev --exclude-dir extra-skip --strict \
    --out "$TMPDIR/_site-dev" "$SITE" >"$TMPDIR/manifest-dev.json"

"$PREMAP" --config "$TMPDIR/premap.toml" --manifest "$TMPDIR/manifest.json" \
    --target failover --exclude-dir extra-skip --strict \
    --out "$TMPDIR/_site-failover" "$SITE" >"$TMPDIR/manifest-failover.json"

# Verify original _site is completely untouched
(cd "$SITE" && find . -type f | sort | xargs sha256sum) >"$TMPDIR/site-after.sha256"
diff -u "$TMPDIR/site-before.sha256" "$TMPDIR/site-after.sha256"

# 1. Identical filenames inside assets-rev/ across all three targets
(cd "$TMPDIR/_site-prod/assets-rev" && ls -1 | sort) >"$TMPDIR/files-prod.txt"
(cd "$TMPDIR/_site-dev/assets-rev" && ls -1 | sort) >"$TMPDIR/files-dev.txt"
(cd "$TMPDIR/_site-failover/assets-rev" && ls -1 | sort) >"$TMPDIR/files-failover.txt"
diff -u "$TMPDIR/files-prod.txt" "$TMPDIR/files-dev.txt"
diff -u "$TMPDIR/files-prod.txt" "$TMPDIR/files-failover.txt"

# 2. Byte-identical binary assets across all targets and input
cmp "$SITE/assets-rev/hero.e15d28a4.webp" "$TMPDIR/_site-prod/assets-rev/hero.e15d28a4.webp"
cmp "$SITE/assets-rev/hero.e15d28a4.webp" "$TMPDIR/_site-dev/assets-rev/hero.e15d28a4.webp"
cmp "$SITE/assets-rev/hero.e15d28a4.webp" "$TMPDIR/_site-failover/assets-rev/hero.e15d28a4.webp"
cmp "$SITE/assets-rev/font.aabbccdd.woff2" "$TMPDIR/_site-prod/assets-rev/font.aabbccdd.woff2"
cmp "$SITE/assets-rev/font.aabbccdd.woff2" "$TMPDIR/_site-dev/assets-rev/font.aabbccdd.woff2"
cmp "$SITE/assets-rev/font.aabbccdd.woff2" "$TMPDIR/_site-failover/assets-rev/font.aabbccdd.woff2"

# 3. Hardlink mode verification on prod: untouched binary shares inode, rewritten files do NOT
INO_SRC_WEBP="$(stat -c %i "$SITE/assets-rev/hero.e15d28a4.webp")"
INO_PROD_WEBP="$(stat -c %i "$TMPDIR/_site-prod/assets-rev/hero.e15d28a4.webp")"
[ "$INO_SRC_WEBP" = "$INO_PROD_WEBP" ] || fail "expected hardlinked binary asset to share inode"

INO_SRC_CSS="$(stat -c %i "$SITE/assets-rev/app.1f81c53a.css")"
INO_PROD_CSS="$(stat -c %i "$TMPDIR/_site-prod/assets-rev/app.1f81c53a.css")"
[ "$INO_SRC_CSS" != "$INO_PROD_CSS" ] || fail "rewritten CSS must not share inode with input"

INO_SRC_HTML="$(stat -c %i "$SITE/index.html")"
INO_PROD_HTML="$(stat -c %i "$TMPDIR/_site-prod/index.html")"
[ "$INO_SRC_HTML" != "$INO_PROD_HTML" ] || fail "rewritten HTML must not share inode with input"

# Permission preservation check
MODE_PROD_HTML="$(stat -c %a "$TMPDIR/_site-prod/index.html")"
[ "$MODE_PROD_HTML" = "755" ] || fail "expected index.html mode 755, got $MODE_PROD_HTML"

# 4. Target-specific absolute URLs in all rewritten site & revved textual files
assert_contains "$TMPDIR/_site-prod/index.html" 'href="https://cdn.example.com/site/prod/assets-rev/app.1f81c53a.css"'
assert_contains "$TMPDIR/_site-prod/index.html" 'src="https://cdn.example.com/site/prod/assets-rev/bundle.99887766.js"'
assert_contains "$TMPDIR/_site-prod/index.html" 'src="https://media.example.com/site/prod/hero.e15d28a4.webp"'
assert_contains "$TMPDIR/_site-prod/app.js" '"https://cdn.example.com/site/prod/assets-rev/app.1f81c53a.css"'
assert_contains "$TMPDIR/_site-prod/mod.mjs" '"https://www.example.com/assets-rev/font.aabbccdd.woff2"'
assert_contains "$TMPDIR/_site-prod/data.json" '"https://media.example.com/site/prod/hero.e15d28a4.webp"'
assert_contains "$TMPDIR/_site-prod/icon.svg" 'href="https://media.example.com/site/prod/hero.e15d28a4.webp"'
assert_contains "$TMPDIR/_site-prod/site.webmanifest" '"https://media.example.com/site/prod/hero.e15d28a4.webp"'
assert_contains "$TMPDIR/_site-prod/feed.xml" '<icon>https://media.example.com/site/prod/hero.e15d28a4.webp</icon>'
assert_contains "$TMPDIR/_site-prod/config.toml" '"https://cdn.example.com/site/prod/assets-rev/app.1f81c53a.css"'
assert_contains "$TMPDIR/_site-prod/assets-rev/app.1f81c53a.css" 'url("https://www.example.com/assets-rev/font.aabbccdd.woff2")'
assert_contains "$TMPDIR/_site-prod/assets-rev/app.1f81c53a.css" 'url("https://media.example.com/site/prod/hero.e15d28a4.webp")'
assert_contains "$TMPDIR/_site-prod/assets-rev/bundle.99887766.js" 'import("https://cdn.example.com/site/prod/assets-rev/chunk.11223344.mjs")'

assert_contains "$TMPDIR/_site-dev/index.html" 'href="https://cdn-dev.example.com/site/dev/assets-rev/app.1f81c53a.css"'
assert_contains "$TMPDIR/_site-dev/assets-rev/app.1f81c53a.css" 'url("https://media-dev.example.com/site/dev/hero.e15d28a4.webp")'
assert_contains "$TMPDIR/_site-dev/assets-rev/app.1f81c53a.css" 'url("https://dev.example.com/assets-rev/font.aabbccdd.woff2")'

assert_contains "$TMPDIR/_site-failover/index.html" 'href="https://backup-cdn.example.net/site/prod/assets-rev/app.1f81c53a.css"'
assert_contains "$TMPDIR/_site-failover/assets-rev/app.1f81c53a.css" 'url("https://backup-cdn.example.net/site/prod/media/hero.e15d28a4.webp")'

# 5. src_dir and --exclude-dir mirrored untouched (never rewritten)
assert_contains "$TMPDIR/_site-prod/assets/css/app.css" 'url("/assets/images/hero.webp")'
assert_contains "$TMPDIR/_site-prod/extra-skip/ignored.html" 'href="/assets/css/app.css"'

# 6. Deterministic byte-sorted manifest output
expected_prod_manifest='{
    "/assets/css/app.css": "https://cdn.example.com/site/prod/assets-rev/app.1f81c53a.css",
    "/assets/fonts/font.woff2": "https://www.example.com/assets-rev/font.aabbccdd.woff2",
    "/assets/images/hero.webp": "https://media.example.com/site/prod/hero.e15d28a4.webp",
    "/assets/js/bundle.js": "https://cdn.example.com/site/prod/assets-rev/bundle.99887766.js",
    "/assets/js/chunk.mjs": "https://cdn.example.com/site/prod/assets-rev/chunk.11223344.mjs"
}'
printf '%s\n' "$expected_prod_manifest" >"$TMPDIR/expected-prod.json"
diff -u "$TMPDIR/expected-prod.json" "$TMPDIR/manifest-prod.json"

# 7. --in-place mode on a copy of _site
cp -a "$SITE" "$TMPDIR/_site-inplace"
"$PREMAP" --config "$TMPDIR/premap.toml" --manifest "$TMPDIR/manifest.json" \
    --target dev --in-place --strict "$TMPDIR/_site-inplace" >"$TMPDIR/manifest-inplace.json"
assert_contains "$TMPDIR/_site-inplace/index.html" 'https://cdn-dev.example.com/site/dev/assets-rev/app.1f81c53a.css'
assert_contains "$TMPDIR/_site-inplace/assets-rev/app.1f81c53a.css" 'https://media-dev.example.com/site/dev/hero.e15d28a4.webp'
cmp "$SITE/assets-rev/hero.e15d28a4.webp" "$TMPDIR/_site-inplace/assets-rev/hero.e15d28a4.webp"
diff -u "$TMPDIR/manifest-dev.json" "$TMPDIR/manifest-inplace.json"

# 8. Empty manifest "{}"
printf '{}\n' >"$TMPDIR/empty-manifest.json"
empty_out="$("$PREMAP" --config - --cdn https://cdn.example.com/assets/ \
    --manifest "$TMPDIR/empty-manifest.json" --out "$TMPDIR/_site-empty" "$SITE")"
[ "$empty_out" = "{}" ] || fail "expected '{}' for empty manifest, got: $empty_out"
cmp "$SITE/index.html" "$TMPDIR/_site-empty/index.html"
cmp "$SITE/assets-rev/hero.e15d28a4.webp" "$TMPDIR/_site-empty/assets-rev/hero.e15d28a4.webp"

# 9. --rewrite-ext replacement (only .html rewritten, .css left untouched)
"$PREMAP" --config - --cdn https://cdn.example.com/assets/ \
    --manifest "$TMPDIR/manifest.json" --rewrite-ext .html \
    --out "$TMPDIR/_site-ext" "$SITE" >"$TMPDIR/manifest-ext.json"
assert_contains "$TMPDIR/_site-ext/index.html" 'https://cdn.example.com/assets/app.1f81c53a.css'
assert_contains "$TMPDIR/_site-ext/assets-rev/app.1f81c53a.css" 'url("./hero.e15d28a4.webp")'
assert_not_contains "$TMPDIR/_site-ext/app.js" 'https://cdn.example.com/'

# 10. YAML and JSON config formats
cat >"$TMPDIR/premap.yaml" <<'EOF'
default_destination: static
destinations:
  static:
    base_url: "https://yaml-cdn.example.com/a/"
    path_layout: flatten
EOF
"$PREMAP" --config "$TMPDIR/premap.yaml" --manifest "$TMPDIR/manifest.json" \
    --out "$TMPDIR/_site-yaml" "$SITE" >"$TMPDIR/manifest-yaml.json"
assert_contains "$TMPDIR/_site-yaml/index.html" 'https://yaml-cdn.example.com/a/app.1f81c53a.css'

cat >"$TMPDIR/premap.json" <<'EOF'
{
  "default_destination": "static",
  "destinations": {
    "static": {
      "base_url": "https://json-cdn.example.com/b/",
      "path_layout": "flatten"
    }
  }
}
EOF
"$PREMAP" --config "$TMPDIR/premap.json" --manifest "$TMPDIR/manifest.json" \
    --out "$TMPDIR/_site-json" "$SITE" >"$TMPDIR/manifest-json.json"
assert_contains "$TMPDIR/_site-json/index.html" 'https://json-cdn.example.com/b/app.1f81c53a.css'

echo "PASS: test_fanout.sh"
