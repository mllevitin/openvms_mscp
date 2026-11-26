# libyaml 0.2.5

This directory contains an unmodified source subset of libyaml 0.2.5:
the public header, library sources, upstream change log, and MIT license.
`src/config.h` is the only locally generated file; it contains only the four
version macros normally produced by the upstream build system.

- Upstream: `https://github.com/yaml/libyaml`
- Tag: `0.2.5`
- Archive: `https://github.com/yaml/libyaml/archive/refs/tags/0.2.5.tar.gz`
- Archive SHA-256:
  `fa240dbf262be053f3898006d502d514936c818e422afdcf33921c63bed9bf2e`

The project builds these files as a private static library so native
little-endian, cross PPC32 big-endian, and physical PPC32 builds use the same
parser implementation. Do not edit the vendored files in place; replace the
directory from a verified upstream archive when updating the dependency.
