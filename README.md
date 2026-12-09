# facet

`facet` rewrites asset references in a static site to CDN URLs using a revision manifest.

## Install

Install the Linux amd64 binary from [GitHub Releases](https://github.com/reidransom/facet/releases) with [mise](https://mise.jdx.dev/):

```sh
mise use --global github:reidransom/facet@0.2.1
```

## Usage

```sh
facet --config - --cdn https://cdn.example.com/ --manifest manifest.json \
  --out _site-prod _site > manifest-prod.json
```

This reads `_site`, writes the rewritten site to `_site-prod`, and saves the resulting CDN URL manifest in `manifest-prod.json`. See the [guide](docs/guide.md) for the input manifest format, configuration, and development commands.
