#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.
set -eu
decoder=$1
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
disk=$tmp/disk
# Keep the owner record beyond the 32-bit byte offset boundary on a sparse disk.
lbn=8388609
dd if=/dev/zero of="$disk" bs=512 count=2 seek="$lbn" 2>/dev/null
printf 'QUORUM  FILE\002' | dd of="$disk" bs=512 seek="$lbn" conv=notrunc 2>/dev/null
printf '\100\121\043\067\001' | dd of="$disk" bs=1 seek=$((lbn * 512 + 68)) conv=notrunc 2>/dev/null
printf '\357\000\000\242' | dd of="$disk" bs=512 seek=$((lbn + 1)) conv=notrunc 2>/dev/null
"$decoder" quorum-disk "$disk" "$lbn" > "$tmp/decoded"
grep -q 'ignore_owner=1 recorded_quorum=0 recorded_votes=0 activity=2717909231$' "$tmp/decoded"
reject() {
    expected=$1
    shift
    if "$decoder" quorum-disk "$@" > "$tmp/stdout" 2> "$tmp/stderr"; then exit 1; else result=$?; fi
    test "$result" = "$expected"
    test ! -s "$tmp/stdout"
    test -s "$tmp/stderr"
}
reject 2 "$disk" 0
reject 66 "$disk" $((lbn + 1))
reject 66 "$tmp/missing" 1
for number in '' -1 +1 ' 1' 1x 4294967295 9999999999999999999999; do
    reject 64 "$disk" "$number"
done
