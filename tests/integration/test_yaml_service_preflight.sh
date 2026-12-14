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
dd if=/dev/zero of="$test_dir/unit1.img" bs=512 count=8 2>/dev/null
dd if=/dev/zero of="$test_dir/unit7.img" bs=512 count=8 2>/dev/null
sed -e "s|/etc/mscpd/cluster-password|$test_dir/password|" \
    -e "s|/var/lib/mscpd/unit1.img|$test_dir/unit1.img|" \
    -e "s|/var/lib/mscpd/unit7.img|$test_dir/unit7.img|" \
    "$example" > "$test_dir/mscpd.yaml"

expect_failure() {
    if "$runtime" --config "$test_dir/mscpd.yaml" --preflight-config > "$test_dir/out" 2> "$test_dir/err"; then
        echo "Expected preflight to reject $1" >&2
        exit 1
    fi
    grep -Fq "$1" "$test_dir/err"
    grep -Fq "$2" "$test_dir/err"
    if grep -Fq 'testpass' "$test_dir/out" "$test_dir/err"; then
        echo "Password contents in diagnostics" >&2
        exit 1
    fi
}

# A named model requires native unit addressing even if its size would
# fall back to generic. A valid HSC configuration leaves both files intact.
sed 's/drive_profile: "generic"/drive_profile: "ra81"/' "$test_dir/mscpd.yaml" > "$test_dir/ra.yaml"
mv "$test_dir/mscpd.yaml" "$test_dir/original.yaml"
cp "$test_dir/ra.yaml" "$test_dir/mscpd.yaml"
expect_failure "drive_profile 'ra81'" 'requires controller.profile: hsc50'
sed 's/profile: "cmdnas-hsc"/profile: "hsc50"/' "$test_dir/ra.yaml" > "$test_dir/mscpd.yaml"
"$runtime" --config "$test_dir/mscpd.yaml" --preflight-config > "$test_dir/out" 2> "$test_dir/err"
grep -Fqx 'Warning: unit 1 drive_profile=ra81 expects 891072 blocks, backend has 8 blocks, using generic' "$test_dir/err"
test "$(wc -c < "$test_dir/unit1.img")" -eq 4096
mv "$test_dir/original.yaml" "$test_dir/mscpd.yaml"

mv "$test_dir/password" "$test_dir/saved"
expect_failure "$test_dir/password" 'Cannot open cluster password file'
mv "$test_dir/saved" "$test_dir/password"
chmod 0644 "$test_dir/password"
expect_failure "$test_dir/password" '0600'
chmod 0600 "$test_dir/password"
printf 'testpass\nextra' > "$test_dir/password"
expect_failure "$test_dir/password" 'invalid password'
printf '%s' 'testpass' > "$test_dir/password"

if [ "$(uname -s)" = Linux ]; then
    cp "$test_dir/mscpd.yaml" "$test_dir/disks.yaml"
    cat >> "$test_dir/mscpd.yaml" <<EOF
  - service: "tmscp"
    unit: 0
    access: "read-only"
    backend:
      type: "tape-device"
      path: "$test_dir/absent-tape"
EOF
    expect_failure "$test_dir/absent-tape" "Cannot open tape"
    mv "$test_dir/disks.yaml" "$test_dir/mscpd.yaml"
fi

mv "$test_dir/unit7.img" "$test_dir/saved"
ln "$test_dir/unit1.img" "$test_dir/unit7.img"
# Exclusive file locks can reject a hard link before the identity check.
expect_failure "$test_dir/unit7.img" 'locked'
mv -f "$test_dir/saved" "$test_dir/unit7.img"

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
dd if=/dev/zero of="$test_dir/unit7.img" bs=512 count=8 2>/dev/null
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

grep -Fq "Cannot open disk '$test_dir/unit7.img'" "$test_dir/timeout.err"
printf '%s\n' "$result"
