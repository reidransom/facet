#!/usr/bin/env bash
set -euo pipefail

FACET="${FACET_BIN:-./facet}"
TMPDIR="$(mktemp -d)"
trap 'rm -rf "$TMPDIR"' EXIT

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

assert_empty() {
    local file="$1"
    local label="$2"
    if [ -s "$file" ]; then
        echo "Expected empty $label ($file), got:" >&2
        cat "$file" >&2
        fail "$label was not empty"
    fi
}

assert_nonempty() {
    local file="$1"
    local label="$2"
    if [ ! -s "$file" ]; then
        fail "expected non-empty $label ($file)"
    fi
}

expect_exit() {
    local expected="$1"
    shift
    local rc=0
    "$@" >"$TMPDIR/last.out" 2>"$TMPDIR/last.err" || rc=$?
    if [ "$rc" -ne "$expected" ]; then
        echo "Expected exit code $expected, got $rc for: $*" >&2
        echo "--- stdout ---" >&2
        cat "$TMPDIR/last.out" >&2
        echo "--- stderr ---" >&2
        cat "$TMPDIR/last.err" >&2
        fail "exit code mismatch"
    fi
}

SITE="$TMPDIR/site"
mkdir -p "$SITE/assets-rev"
cat >"$SITE/index.html" <<'EOF'
<!doctype html>
<link rel="stylesheet" href="/assets/css/app.css">
<img src="/assets/images/hero.webp">
EOF
cat >"$SITE/assets-rev/app.1f81c53a.css" <<'EOF'
.hero { background: url("./hero.e15d28a4.webp"); }
EOF
printf 'WEBP_DATA' >"$SITE/assets-rev/hero.e15d28a4.webp"

cat >"$TMPDIR/manifest.json" <<'EOF'
{
  "/assets/css/app.css": "/assets-rev/app.1f81c53a.css",
  "/assets/images/hero.webp": "/assets-rev/hero.e15d28a4.webp"
}
EOF

cat >"$TMPDIR/strict-fail-manifest.json" <<'EOF'
{
  "/assets/css/app.css": "/assets-rev/app.1f81c53a.css",
  "/assets/images/hero.webp": "/assets-rev/hero.e15d28a4.webp",
  "/assets/unused.js": "/assets-rev/unused.22222222.js"
}
EOF

cat >"$TMPDIR/facet.toml" <<'EOF'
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
EOF

# ---------------------------------------------------------------------------
# 1. Default behavior without -q prints manifest to stdout (baseline)
# ---------------------------------------------------------------------------
cp -a "$SITE" "$TMPDIR/site-default"
expect_exit 0 "$FACET" --config "$TMPDIR/facet.toml" --manifest "$TMPDIR/manifest.json" \
    --in-place "$TMPDIR/site-default"
cp "$TMPDIR/last.out" "$TMPDIR/expected-manifest.json"
assert_nonempty "$TMPDIR/expected-manifest.json" "default stdout manifest"
assert_empty "$TMPDIR/last.err" "default stderr"
grep -Fq '"/assets/css/app.css": "https://cdn.example.com/prod/app.1f81c53a.css"' "$TMPDIR/expected-manifest.json" \
    || fail "default stdout missing expected CSS URL"
grep -Fq '"/assets/images/hero.webp": "https://media.example.com/prod/hero.e15d28a4.webp"' "$TMPDIR/expected-manifest.json" \
    || fail "default stdout missing expected media URL"

# --help lists -q, --quiet
expect_exit 0 "$FACET" --help
grep -Fq -- "-q, --quiet" "$TMPDIR/last.out" || fail "--help output missing -q, --quiet"

# ---------------------------------------------------------------------------
# 2. --in-place -q and --in-place --quiet
# ---------------------------------------------------------------------------
cp -a "$SITE" "$TMPDIR/site-q"
expect_exit 0 "$FACET" --config "$TMPDIR/facet.toml" --manifest "$TMPDIR/manifest.json" \
    --in-place -q "$TMPDIR/site-q"
assert_empty "$TMPDIR/last.out" "--in-place -q stdout"
assert_empty "$TMPDIR/last.err" "--in-place -q stderr"
diff -ru "$TMPDIR/site-default" "$TMPDIR/site-q"

cp -a "$SITE" "$TMPDIR/site-quiet"
expect_exit 0 "$FACET" --config "$TMPDIR/facet.toml" --manifest "$TMPDIR/manifest.json" \
    --in-place --quiet "$TMPDIR/site-quiet"
assert_empty "$TMPDIR/last.out" "--in-place --quiet stdout"
assert_empty "$TMPDIR/last.err" "--in-place --quiet stderr"
diff -ru "$TMPDIR/site-default" "$TMPDIR/site-quiet"

# ---------------------------------------------------------------------------
# 3. --out DIR -q and --out DIR -q --manifest-out FILE
# ---------------------------------------------------------------------------
expect_exit 0 "$FACET" --config "$TMPDIR/facet.toml" --manifest "$TMPDIR/manifest.json" \
    --out "$TMPDIR/out-q" -q "$SITE"
assert_empty "$TMPDIR/last.out" "--out -q stdout"
assert_empty "$TMPDIR/last.err" "--out -q stderr"
diff -ru "$TMPDIR/site-default" "$TMPDIR/out-q"

expect_exit 0 "$FACET" --config "$TMPDIR/facet.toml" --manifest "$TMPDIR/manifest.json" \
    --out "$TMPDIR/out-q-manifest" -q --manifest-out "$TMPDIR/out-manifest.json" "$SITE"
assert_empty "$TMPDIR/last.out" "--out -q --manifest-out stdout"
assert_empty "$TMPDIR/last.err" "--out -q --manifest-out stderr"
diff -ru "$TMPDIR/site-default" "$TMPDIR/out-q-manifest"
diff -u "$TMPDIR/expected-manifest.json" "$TMPDIR/out-manifest.json"

# ---------------------------------------------------------------------------
# 4. --dry-run -q --strict (pass and fail)
# ---------------------------------------------------------------------------
expect_exit 0 "$FACET" --config "$TMPDIR/facet.toml" --manifest "$TMPDIR/manifest.json" \
    --dry-run -q --strict --manifest-out "$TMPDIR/dry-manifest.json" "$SITE"
assert_empty "$TMPDIR/last.out" "--dry-run -q --strict pass stdout"
assert_empty "$TMPDIR/last.err" "--dry-run -q --strict pass stderr"
[ ! -e "$TMPDIR/dry-manifest.json" ] || fail "--dry-run -q must not create --manifest-out"

expect_exit 1 "$FACET" --config "$TMPDIR/facet.toml" --manifest "$TMPDIR/strict-fail-manifest.json" \
    --dry-run -q --strict "$SITE"
assert_empty "$TMPDIR/last.out" "--dry-run -q --strict fail stdout"
assert_nonempty "$TMPDIR/last.err" "--dry-run -q --strict fail stderr"
grep -Fq '/assets/unused.js' "$TMPDIR/last.err" \
    || fail "expected unreferenced manifest entry diagnostic in stderr"

# ---------------------------------------------------------------------------
# 5. Errors with -q / --quiet still print to stderr
# ---------------------------------------------------------------------------
# Usage error (exit 2)
expect_exit 2 "$FACET" -q --out "$TMPDIR/out-err" --in-place \
    --manifest "$TMPDIR/manifest.json" "$SITE"
assert_empty "$TMPDIR/last.out" "usage error -q stdout"
assert_nonempty "$TMPDIR/last.err" "usage error -q stderr"

# Bad manifest JSON (exit 1)
printf '{not-valid-json' >"$TMPDIR/bad-manifest.json"
expect_exit 1 "$FACET" --config "$TMPDIR/facet.toml" --manifest "$TMPDIR/bad-manifest.json" \
    --dry-run --quiet "$SITE"
assert_empty "$TMPDIR/last.out" "bad manifest --quiet stdout"
assert_nonempty "$TMPDIR/last.err" "bad manifest --quiet stderr"

echo "PASS: test_quiet.sh"
