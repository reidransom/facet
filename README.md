# facet

`facet` rewrites asset references in a static site to CDN URLs using a revision manifest.

## Install

Install a prebuilt binary from [GitHub Releases](https://github.com/reidransom/facet/releases) with [mise](https://mise.jdx.dev/):

```sh
mise use --global github:reidransom/facet@latest
```

If mise's minimum release age excludes a new release, replace `latest` with its exact version. Version `0.2.1` is Linux amd64 only; other platforms need a release with a [matching archive](docs/guide.md#prebuilt-binaries).

## Usage

```sh
facet --config - --cdn https://cdn.example.com/ --manifest manifest.json \
  --out _site-prod _site > manifest-prod.json
```

This reads `_site`, writes the rewritten site to `_site-prod`, and saves the resulting CDN URL manifest in `manifest-prod.json`. See the [guide](docs/guide.md) for the input manifest format, configuration, and development commands.
