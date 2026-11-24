#!/usr/bin/env bash
set -euo pipefail

PREMAP="${PREMAP_BIN:-./premap}"
TMPDIR="$(mktemp -d)"
trap 'chmod -R u+rwX "$TMPDIR" 2>/dev/null || true; rm -rf "$TMPDIR"' EXIT

fail() {
    echo "FAIL: $*" >&2
    exit 1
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

assert_no_canary() {
    local canary="$1"
    if grep -Fq -- "$canary" "$TMPDIR/last.err" || grep -Fq -- "$canary" "$TMPDIR/last.out"; then
        echo "SECRET LEAK DETECTED: '$canary' appeared in output!" >&2
        cat "$TMPDIR/last.err" >&2
        fail "secret redaction violation"
    fi
}

SITE="$TMPDIR/site"
mkdir -p "$SITE/assets-rev"
cat >"$SITE/index.html" <<'EOF'
<link href="/assets/app.css">
EOF
cat >"$SITE/assets-rev/app.11111111.css" <<'EOF'
body { color: black; }
EOF

cat >"$TMPDIR/manifest.json" <<'EOF'
{
  "/assets/app.css": "/assets-rev/app.11111111.css"
}
EOF

# ---------------------------------------------------------------------------
# Part 1: CLI usage errors (exit code 2) & help/version (exit code 0)
# ---------------------------------------------------------------------------
expect_exit 0 "$PREMAP" --help
expect_exit 0 "$PREMAP" -h
expect_exit 0 "$PREMAP" --version
expect_exit 0 "$PREMAP" -V

# Missing --manifest
expect_exit 2 "$PREMAP" --out "$TMPDIR/out-u1" "$SITE"
# Missing INPUT_DIR
expect_exit 2 "$PREMAP" --manifest "$TMPDIR/manifest.json" --dry-run
# Extra positional arg
expect_exit 2 "$PREMAP" --manifest "$TMPDIR/manifest.json" --dry-run "$SITE" "$SITE"
# Combining --out and --in-place
expect_exit 2 "$PREMAP" --manifest "$TMPDIR/manifest.json" --out "$TMPDIR/out-u2" --in-place "$SITE"
# Neither --out, --in-place, nor --dry-run
expect_exit 2 "$PREMAP" --manifest "$TMPDIR/manifest.json" "$SITE"
# Invalid --path-layout
expect_exit 2 "$PREMAP" --manifest "$TMPDIR/manifest.json" --path-layout bogus --dry-run "$SITE"
# Invalid --link-mode
expect_exit 2 "$PREMAP" --manifest "$TMPDIR/manifest.json" --link-mode bogus --out "$TMPDIR/out-u3" "$SITE"
# --link-mode combined with --in-place
expect_exit 2 "$PREMAP" --manifest "$TMPDIR/manifest.json" --link-mode hardlink --in-place "$SITE"

# ---------------------------------------------------------------------------
# Part 2: Invalid base_url & secret redaction across TOML, YAML, JSON (Criterion 4)
# ---------------------------------------------------------------------------
CANARY_PASS="CANARY_SUPER_SECRET_PASSWORD_987654"
CANARY_KEY="CANARY_API_TOKEN_VALUE_XYZ123"

# Invalid base_url: HTTP without --allow-http
expect_exit 1 "$PREMAP" --config - --cdn "http://cdn.example.com/assets/" \
    --manifest "$TMPDIR/manifest.json" --dry-run "$SITE"

# Invalid base_url: credentials, query, fragment, missing trailing slash, dot segment, %2F
for bad_url in \
    "https://user:${CANARY_PASS}@cdn.example.com/assets/" \
    "https://cdn.example.com/assets/?token=${CANARY_PASS}" \
    "https://cdn.example.com/assets/#${CANARY_PASS}" \
    "https://cdn.example.com/assets" \
    "https://cdn.example.com/assets/../secret/" \
    "https://cdn.example.com/assets/%2F/"; do
    expect_exit 1 "$PREMAP" --config - --cdn "$bad_url" \
        --manifest "$TMPDIR/manifest.json" --dry-run "$SITE"
    assert_no_canary "$CANARY_PASS"
done

# TOML secret redaction: invalid base_url + unknown key
cat >"$TMPDIR/bad-url.toml" <<EOF
default_destination = "static"
[destinations.static]
base_url = "https://user:${CANARY_PASS}@cdn.example.com/assets/"
EOF
expect_exit 1 "$PREMAP" --config "$TMPDIR/bad-url.toml" --manifest "$TMPDIR/manifest.json" --dry-run "$SITE"
assert_no_canary "$CANARY_PASS"

cat >"$TMPDIR/unknown-key.toml" <<EOF
default_destination = "static"
api_secret = "${CANARY_KEY}"
[destinations.static]
base_url = "https://cdn.example.com/assets/"
EOF
expect_exit 1 "$PREMAP" --config "$TMPDIR/unknown-key.toml" --manifest "$TMPDIR/manifest.json" --dry-run "$SITE"
assert_no_canary "$CANARY_KEY"

# YAML secret redaction
cat >"$TMPDIR/bad.yaml" <<EOF
default_destination: static
destinations:
  static:
    base_url: "https://user:${CANARY_PASS}@cdn.example.com/assets/"
EOF
expect_exit 1 "$PREMAP" --config "$TMPDIR/bad.yaml" --manifest "$TMPDIR/manifest.json" --dry-run "$SITE"
assert_no_canary "$CANARY_PASS"

cat >"$TMPDIR/unknown.yaml" <<EOF
default_destination: static
secret_token: "${CANARY_KEY}"
destinations:
  static:
    base_url: "https://cdn.example.com/assets/"
EOF
expect_exit 1 "$PREMAP" --config "$TMPDIR/unknown.yaml" --manifest "$TMPDIR/manifest.json" --dry-run "$SITE"
assert_no_canary "$CANARY_KEY"

# JSON secret redaction
cat >"$TMPDIR/bad.json" <<EOF
{
  "default_destination": "static",
  "destinations": {
    "static": {
      "base_url": "https://cdn.example.com/${CANARY_PASS}"
    }
  }
}
EOF
expect_exit 1 "$PREMAP" --config "$TMPDIR/bad.json" --manifest "$TMPDIR/manifest.json" --dry-run "$SITE"
assert_no_canary "$CANARY_PASS"

# ---------------------------------------------------------------------------
# Part 3: --out overlap rejection
# ---------------------------------------------------------------------------
expect_exit 1 "$PREMAP" --config - --cdn https://cdn.example.com/a/ \
    --manifest "$TMPDIR/manifest.json" --out "$SITE" "$SITE"
expect_exit 1 "$PREMAP" --config - --cdn https://cdn.example.com/a/ \
    --manifest "$TMPDIR/manifest.json" --out "$SITE/nested-out" "$SITE"
expect_exit 1 "$PREMAP" --config - --cdn https://cdn.example.com/a/ \
    --manifest "$TMPDIR/manifest.json" --out "$TMPDIR" "$SITE"

# ---------------------------------------------------------------------------
# Part 4: Atomicity — mid-run failures leave zero partial files & untouched input (Criterion 5)
# ---------------------------------------------------------------------------
# 4a. Mid-run worker read failure (unreadable file when not root)
if [ "$(id -u)" -ne 0 ]; then
    ATOMIC_IN="$TMPDIR/atomic-in"
    ATOMIC_PARENT="$TMPDIR/atomic-parent"
    mkdir -p "$ATOMIC_IN/assets-rev" "$ATOMIC_PARENT"
    cat >"$ATOMIC_IN/a.html" <<'EOF'
<link href="/assets/app.css">
EOF
    cat >"$ATOMIC_IN/b.html" <<'EOF'
<link href="/assets/app.css">
EOF
    cat >"$ATOMIC_IN/assets-rev/app.11111111.css" <<'EOF'
body {}
EOF
    chmod 000 "$ATOMIC_IN/b.html"

    expect_exit 1 "$PREMAP" --config - --cdn https://cdn.example.com/a/ \
        --manifest "$TMPDIR/manifest.json" --out "$ATOMIC_PARENT/out" "$ATOMIC_IN"

    # Verify zero partial output and zero leftover .premap-stage-* directories
    [ ! -e "$ATOMIC_PARENT/out" ] || fail "partial --out directory was left behind after mid-run failure"
    LEFT="$(find "$ATOMIC_PARENT" -mindepth 1 | wc -l)"
    [ "$LEFT" = "0" ] || fail "leftover staging artifacts found in $ATOMIC_PARENT"

    # Also verify pre-existing --out directory is preserved untouched on mid-run failure
    mkdir -p "$ATOMIC_PARENT/existing-out"
    printf 'ORIGINAL_DEPLOY\n' >"$ATOMIC_PARENT/existing-out/sentinel.txt"
    expect_exit 1 "$PREMAP" --config - --cdn https://cdn.example.com/a/ \
        --manifest "$TMPDIR/manifest.json" --out "$ATOMIC_PARENT/existing-out" "$ATOMIC_IN"
    [ "$(cat "$ATOMIC_PARENT/existing-out/sentinel.txt")" = "ORIGINAL_DEPLOY" ] || fail "existing --out was corrupted on mid-run failure"
    STAGE_LEFT="$(find "$ATOMIC_PARENT" -maxdepth 1 -name '.premap-stage-*' | wc -l)"
    [ "$STAGE_LEFT" = "0" ] || fail "leftover .premap-stage-* found after failed swap"

    chmod 644 "$ATOMIC_IN/b.html"
    grep -Fq 'href="/assets/app.css"' "$ATOMIC_IN/a.html" || fail "INPUT_DIR was mutated"
fi

# 4b. --strict failure in --out mode aborts staging BEFORE commit (zero partial files)
STRICT_PARENT="$TMPDIR/strict-parent"
mkdir -p "$STRICT_PARENT"
cat >"$TMPDIR/strict-manifest.json" <<'EOF'
{
  "/assets/app.css": "/assets-rev/app.11111111.css",
  "/assets/unused.js": "/assets-rev/unused.22222222.js"
}
EOF
cat >"$TMPDIR/strict.toml" <<'EOF'
default_destination = "static"
[destinations.static]
base_url = "https://cdn.example.com/a/"
path_layout = "flatten"
[destinations.media]
base_url = "https://media.example.com/a/"
path_layout = "flatten"
[[routes]]
match = ["**/*.webp"]
destination = "media"
EOF

expect_exit 1 "$PREMAP" --config "$TMPDIR/strict.toml" --manifest "$TMPDIR/strict-manifest.json" \
    --strict --out "$STRICT_PARENT/out" "$SITE"

[ ! -e "$STRICT_PARENT/out" ] || fail "--strict failure must not create --out"
STRICT_LEFT="$(find "$STRICT_PARENT" -mindepth 1 | wc -l)"
[ "$STRICT_LEFT" = "0" ] || fail "leftover staging files after --strict failure"
grep -Fq 'unused route[0]' "$TMPDIR/last.err" || fail "expected unused route diagnostic in stderr"
grep -Fq '/assets/unused.js' "$TMPDIR/last.err" || fail "expected unreferenced manifest entry diagnostic in stderr"

# 4c. --strict failure in --in-place mode leaves INPUT_DIR 100% untouched
cp -a "$SITE" "$TMPDIR/site-strict-inplace"
(cd "$TMPDIR/site-strict-inplace" && find . -type f | sort | xargs sha256sum) >"$TMPDIR/strict-in-before.sha256"
expect_exit 1 "$PREMAP" --config "$TMPDIR/strict.toml" --manifest "$TMPDIR/strict-manifest.json" \
    --strict --in-place "$TMPDIR/site-strict-inplace"
(cd "$TMPDIR/site-strict-inplace" && find . -type f | sort | xargs sha256sum) >"$TMPDIR/strict-in-after.sha256"
diff -u "$TMPDIR/strict-in-before.sha256" "$TMPDIR/strict-in-after.sha256"

echo "PASS: test_validation_and_atomicity.sh"
