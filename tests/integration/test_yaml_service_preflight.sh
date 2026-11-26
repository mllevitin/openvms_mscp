#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.

# Exercise the packaged multi-file example through no-network preflight.

set -eu

runtime=${1:-}
example=${2:-}

if [ ! -x "$runtime" ] || [ ! -f "$example" ]; then
    echo "Usage: $0 RUNTIME SERVICE_YAML_EXAMPLE" >&2
    exit 64
fi

test_dir=$(mktemp -d "${TMPDIR:-/tmp}/mscpd-service-preflight.XXXXXX")
trap 'rm -rf "$test_dir"' EXIT HUP INT TERM
umask 077

printf '%s' 'testpass' > "$test_dir/password"
dd if=/dev/zero of="$test_dir/unit1.img" bs=512 count=8 status=none
dd if=/dev/zero of="$test_dir/unit7.img" bs=512 count=8 status=none
sed -e "s|/etc/mscpd/cluster-password|$test_dir/password|" \
    -e "s|/var/lib/mscpd/unit1.img|$test_dir/unit1.img|" \
    -e "s|/var/lib/mscpd/unit7.img|$test_dir/unit7.img|" \
    "$example" > "$test_dir/mscpd.yaml"

result=$(
    "$runtime" --config "$test_dir/mscpd.yaml" --preflight-config
)
expected='config_valid=1 files_valid=1 peer_mode=cluster peers=0 peer_limit=8 disk_units=2 tape_units=0 network_opened=0 image_checked=1 image_opened=0'
if [ "$result" != "$expected" ]; then
    echo "Unexpected service preflight result: $result" >&2
    exit 1
fi

rm -f "$test_dir/unit7.img"
"$runtime" --config "$test_dir/mscpd.yaml" --preflight-config \
    --preflight-wait-ms 2000 > "$test_dir/wait.out" 2> "$test_dir/wait.err" &
wait_pid=$!
sleep 1
dd if=/dev/zero of="$test_dir/unit7.img" bs=512 count=8 status=none
wait "$wait_pid"
if ! grep -Fq 'Runtime backends not ready:' "$test_dir/wait.err" \
    || ! grep -Fxq "$expected" "$test_dir/wait.out"; then
    echo "Late backend readiness was not recovered" >&2
    exit 1
fi

rm -f "$test_dir/unit7.img"
if "$runtime" --config "$test_dir/mscpd.yaml" --preflight-config \
    --preflight-wait-ms 250 > "$test_dir/timeout.out" 2> "$test_dir/timeout.err"; then
    echo "Absent backend did not hit the bounded readiness timeout" >&2
    exit 1
fi

printf '%s\n' "$result"
