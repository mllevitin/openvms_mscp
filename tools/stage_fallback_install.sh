#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.

# Install tree for a native fallback build on a host without CMake.

set -eu

build_dir=${1:-}
destination=${2:-}
prefix=${3:-/usr}

if [ -z "$build_dir" ] || [ -z "$destination" ]; then
    echo "Usage: $0 BUILD_DIR DESTDIR [PREFIX]" >&2
    exit 64
fi
case "$destination" in
    /*) ;;
    *) echo "DESTDIR must be an absolute path" >&2; exit 64 ;;
esac
case "$prefix" in
    /*) ;;
    *) echo "PREFIX must be an absolute path" >&2; exit 64 ;;
esac
if [ "$destination" = / ]; then
    echo "Use a staging directory instead of installing directly into /" >&2
    exit 64
fi

for name in mscpd-nisca-active mscpd-nisca-passive mscpd-wire-decode mscpd-ra81; do
    if [ ! -x "$build_dir/$name" ]; then
        echo "Missing executable $build_dir/$name" >&2
        exit 66
    fi
done

install -D -m 0755 "$build_dir/mscpd-nisca-active" "$destination$prefix/sbin/mscpd-nisca-active"
install -D -m 0755 "$build_dir/mscpd-nisca-passive" "$destination$prefix/sbin/mscpd-nisca-passive"
install -D -m 0755 "$build_dir/mscpd-ra81" "$destination$prefix/bin/mscpd-ra81"
install -D -m 0755 "$build_dir/mscpd-wire-decode" "$destination$prefix/bin/mscpd-wire-decode"

install -d -m 0755 "$destination$prefix/lib/systemd/system"
sed -e "s|@CMAKE_INSTALL_FULL_DOCDIR@|$prefix/share/doc/mscpd|g" -e "s|@CMAKE_INSTALL_FULL_SBINDIR@|$prefix/sbin|g" packaging/mscpd.service.in > "$destination$prefix/lib/systemd/system/mscpd.service"
chmod 0644 "$destination$prefix/lib/systemd/system/mscpd.service"

install -D -m 0644 packaging/mscpd.sysusers "$destination$prefix/lib/sysusers.d/mscpd.conf"
install -D -m 0644 packaging/mscpd.tmpfiles "$destination$prefix/lib/tmpfiles.d/mscpd.conf"
install -D -m 0644 configs/mscpd.yaml.example "$destination$prefix/share/doc/mscpd/examples/mscpd.yaml.example"
install -D -m 0644 configs/mscpd-service.yaml.example "$destination$prefix/share/doc/mscpd/examples/mscpd-service.yaml.example"
install -D -m 0644 third_party/libyaml/License "$destination$prefix/share/doc/mscpd/licenses/libyaml-LICENSE"
install -m 0644 packaging/mscpd-write.conf.example "$destination$prefix/share/doc/mscpd/examples/mscpd-write.conf.example"
for document in README.md LICENSE NOTICE docs/ARCHITECTURE.md docs/CONFIGURATION.md docs/RA81_RCT.md docs/HISTORY.md docs/OPERATIONS.md docs/COMPOSE.md docs/CLUSTER_LOCKING.md docs/TODO.md; do
    install -m 0644 "$document" "$destination$prefix/share/doc/mscpd/$(basename "$document")"
done

for screen in docs/screenshots/show-cluster.svg docs/screenshots/show-device.svg docs/screenshots/hsc-console.svg; do
    install -D -m 0644 "$screen" "$destination$prefix/share/doc/mscpd/$screen"
done

printf 'staged=%s\n' "$destination"
printf 'prefix=%s\n' "$prefix"
