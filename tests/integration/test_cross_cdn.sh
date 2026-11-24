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

# ---------------------------------------------------------------------------
# Part 1: Cross-CDN intra-asset proof + nested rev_dir + boundary guards + UTF-8
# ---------------------------------------------------------------------------
SITE="$TMPDIR/site1"
mkdir -p "$SITE/assets-rev/css/sub" "$SITE/assets-rev/img"

# Flat cross-CDN CSS proof (PRD §11 Criterion 2)
cat >"$SITE/assets-rev/app.1f81c53a.css" <<'EOF'
.hero { background: url("./hero.e15d28a4.webp"); }
.hero-single { background: url('./hero.e15d28a4.webp?v=2#top'); }
.icon { mask-image: url("./%C3%A9%20100%25%2B%21.a1b2c3d4.svg#glyph"); }
EOF

# Nested rev_dir CSS referencing sibling dir and child dir
cat >"$SITE/assets-rev/css/nested.11112222.css" <<'EOF'
@import "./sub/part.55556666.css";
.banner { background: url("../img/banner.33334444.webp"); }
.flat-ref { background: url("../hero.e15d28a4.webp"); }
EOF
cat >"$SITE/assets-rev/css/sub/part.55556666.css" <<'EOF'
.part { color: red; }
EOF

printf 'WEBP_HERO' >"$SITE/assets-rev/hero.e15d28a4.webp"
printf 'WEBP_BANNER' >"$SITE/assets-rev/img/banner.33334444.webp"
printf '<svg/>' >"$SITE/assets-rev/é 100%+!.a1b2c3d4.svg"
printf 'console.log(1);\n' >"$SITE/assets-rev/app.deadbeef.js"

# Site file exercising left/right boundary guards, quotes, srcset, query, fragment, UTF-8
cat >"$SITE/index.html" <<'EOF'
<script src="/assets/app.js"></script>
<script src='/assets/app.js?v=1#hash'></script>
<script>const u = `/assets/app.js`;</script>
<img srcset="/assets/images/hero.webp 1x, /assets/images/hero.webp?w=2 2x">
<img src="/assets/icons/é 100%+!.svg#icon">
<img src="/assets/icons/%C3%A9%20100%25%2B%21.svg">
<a href="https://other.com/assets/app.js">third-party</a>
<a href="http://third.example/assets/app.js">third-party-http</a>
<a href="/prefix/assets/app.js">prefixed</a>
<a href="/assets/app.js.map">sourcemap</a>
<a href="/assets-rev/hero.e15d28a4.webp">direct-revved</a>
EOF

cat >"$TMPDIR/manifest1.json" <<'EOF'
{
  "/assets/css/app.css": "/assets-rev/app.1f81c53a.css",
  "/assets/css/nested.css": "/assets-rev/css/nested.11112222.css",
  "/assets/css/part.css": "/assets-rev/css/sub/part.55556666.css",
  "/assets/images/hero.webp": "/assets-rev/hero.e15d28a4.webp",
  "/assets/images/banner.webp": "/assets-rev/img/banner.33334444.webp",
  "/assets/icons/é 100%+!.svg": "/assets-rev/é 100%+!.a1b2c3d4.svg",
  "/assets/app.js": "/assets-rev/app.deadbeef.js"
}
EOF

cat >"$TMPDIR/config1.toml" <<'EOF'
default_destination = "static"

[destinations.static]
base_url = "https://cdn.example.com/prod/"
path_layout = "flatten"
encode_paths = true

[destinations.media]
base_url = "https://media.example.com/prod/"
path_layout = "strip_prefix"
strip_prefix = "/assets-rev/"
encode_paths = true

[[routes]]
match = ["**/*.webp"]
destination = "media"
EOF

"$PREMAP" --config "$TMPDIR/config1.toml" --manifest "$TMPDIR/manifest1.json" \
    --out "$TMPDIR/out1" "$SITE" >"$TMPDIR/out1-manifest.json"

# Criterion 2: Cross-CDN intra-asset proof, filename preserved
[ -f "$TMPDIR/out1/assets-rev/app.1f81c53a.css" ] || fail "app.1f81c53a.css filename changed"
assert_contains "$TMPDIR/out1/assets-rev/app.1f81c53a.css" 'url("https://media.example.com/prod/hero.e15d28a4.webp")'
assert_contains "$TMPDIR/out1/assets-rev/app.1f81c53a.css" "url('https://media.example.com/prod/hero.e15d28a4.webp?v=2#top')"
assert_contains "$TMPDIR/out1/assets-rev/app.1f81c53a.css" 'url("https://cdn.example.com/prod/%C3%A9%20100%25%2B%21.a1b2c3d4.svg#glyph")'

# Nested rev_dir relative references
[ -f "$TMPDIR/out1/assets-rev/css/nested.11112222.css" ] || fail "nested CSS filename changed"
assert_contains "$TMPDIR/out1/assets-rev/css/nested.11112222.css" '@import "https://cdn.example.com/prod/part.55556666.css";'
assert_contains "$TMPDIR/out1/assets-rev/css/nested.11112222.css" 'url("https://media.example.com/prod/img/banner.33334444.webp")'
assert_contains "$TMPDIR/out1/assets-rev/css/nested.11112222.css" 'url("https://media.example.com/prod/hero.e15d28a4.webp")'

# Criterion 3: Boundary guards + UTF-8/encoded + query/fragment/srcset
assert_contains "$TMPDIR/out1/index.html" '<script src="https://cdn.example.com/prod/app.deadbeef.js"></script>'
assert_contains "$TMPDIR/out1/index.html" "<script src='https://cdn.example.com/prod/app.deadbeef.js?v=1#hash'></script>"
assert_contains "$TMPDIR/out1/index.html" 'const u = `https://cdn.example.com/prod/app.deadbeef.js`;'
assert_contains "$TMPDIR/out1/index.html" 'srcset="https://media.example.com/prod/hero.e15d28a4.webp 1x, https://media.example.com/prod/hero.e15d28a4.webp?w=2 2x"'
assert_contains "$TMPDIR/out1/index.html" '<img src="https://cdn.example.com/prod/%C3%A9%20100%25%2B%21.a1b2c3d4.svg#icon">'
assert_contains "$TMPDIR/out1/index.html" '<img src="https://cdn.example.com/prod/%C3%A9%20100%25%2B%21.a1b2c3d4.svg">'
# Count occurrences of encoded SVG URL in index.html (both literal and encoded refs rewritten)
SVG_COUNT="$(grep -Fc 'https://cdn.example.com/prod/%C3%A9%20100%25%2B%21.a1b2c3d4.svg' "$TMPDIR/out1/index.html")"
[ "$SVG_COUNT" = "2" ] || fail "expected both literal and encoded UTF-8 SVG refs rewritten, got count=$SVG_COUNT"

# Preserved untouched (left & right boundary guards)
assert_contains "$TMPDIR/out1/index.html" '<a href="https://other.com/assets/app.js">third-party</a>'
assert_contains "$TMPDIR/out1/index.html" '<a href="http://third.example/assets/app.js">third-party-http</a>'
assert_contains "$TMPDIR/out1/index.html" '<a href="/prefix/assets/app.js">prefixed</a>'
assert_contains "$TMPDIR/out1/index.html" '<a href="/assets/app.js.map">sourcemap</a>'
# Without --match-revved, direct revved ref in site file stays untouched
assert_contains "$TMPDIR/out1/index.html" '<a href="/assets-rev/hero.e15d28a4.webp">direct-revved</a>'

# With --match-revved, direct revved ref IS rewritten
"$PREMAP" --config "$TMPDIR/config1.toml" --manifest "$TMPDIR/manifest1.json" \
    --match-revved --out "$TMPDIR/out1-revved" "$SITE" >"$TMPDIR/out1-revved-manifest.json"
assert_contains "$TMPDIR/out1-revved/index.html" '<a href="https://media.example.com/prod/hero.e15d28a4.webp">direct-revved</a>'

# ---------------------------------------------------------------------------
# Part 2: Single-pass immunity (replacement URL contains another search token)
# ---------------------------------------------------------------------------
SITE2="$TMPDIR/site2"
mkdir -p "$SITE2/assets-rev"
cat >"$SITE2/index.html" <<'EOF'
<a href="/a.js">A</a>
<a href="/assets-rev/a.js">B</a>
EOF
cat >"$TMPDIR/manifest2.json" <<'EOF'
{
  "/a.js": "/assets-rev/a.js",
  "/assets-rev/a.js": "/assets-rev/b.js"
}
EOF
"$PREMAP" --config - --cdn https://cdn.example.com/ --path-layout preserve \
    --manifest "$TMPDIR/manifest2.json" --out "$TMPDIR/out2" "$SITE2" >"$TMPDIR/out2-manifest.json"

assert_contains "$TMPDIR/out2/index.html" '<a href="https://cdn.example.com/assets-rev/a.js">A</a>'
assert_contains "$TMPDIR/out2/index.html" '<a href="https://cdn.example.com/assets-rev/b.js">B</a>'
assert_not_contains "$TMPDIR/out2/index.html" 'https://cdn.example.com/https://'

echo "PASS: test_cross_cdn.sh"
