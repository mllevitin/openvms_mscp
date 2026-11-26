#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.

# Verify that the configured systemd unit uses only the versioned YAML path.

set -eu

unit=${1:-}
expected_binary=${2:-}

if [ ! -f "$unit" ] || [ -z "$expected_binary" ]; then
    echo "Usage: $0 UNIT EXPECTED_BINARY" >&2
    exit 64
fi

require_exactly_one() {
    expected=$1
    count=$(grep -Fxc "$expected" "$unit" || true)
    if [ "$count" -ne 1 ]; then
        echo "Expected exactly one line: $expected" >&2
        exit 1
    fi
}

reject_text() {
    rejected=$1
    if grep -Fq "$rejected" "$unit"; then
        echo "Disallowed legacy entry in service unit: $rejected" >&2
        exit 1
    fi
}

require_exactly_one "ConditionPathExists=/etc/mscpd/mscpd.yaml"
require_exactly_one "ExecStartPre=$expected_binary --config /etc/mscpd/mscpd.yaml --preflight-config --preflight-wait-ms 15000"
require_exactly_one "ExecStart=$expected_binary --config /etc/mscpd/mscpd.yaml"
require_exactly_one "SupplementaryGroups=disk cdrom tape"
require_exactly_one "TasksMax=16"
require_exactly_one "StartLimitIntervalSec=120"
require_exactly_one "StartLimitBurst=3"
require_exactly_one "TimeoutStartSec=60"
require_exactly_one "Restart=on-failure"
require_exactly_one "RestartSec=5"

reject_text "EnvironmentFile="
reject_text '${MSCPD_'
reject_text "/etc/mscpd/mscpd.env"
reject_text "DevicePolicy="
reject_text "DeviceAllow="
reject_text "BindPaths="
reject_text "BindReadOnlyPaths="
reject_text "PrivateDevices="

echo "service_yaml_checks=18 failures=0"
