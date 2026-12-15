#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.

# Native fallback for a minimal host without CMake.

set -eu

build_dir=${1:-build/native-cc}
compiler=${MSCPD_NATIVE_CC:-cc}
archiver=${MSCPD_NATIVE_AR:-ar}
test_runner=${MSCPD_TEST_RUNNER:-}
project_dir=$(pwd -P)
fixture_define=-DMSCPD_FIXTURE_DIR=\"${project_dir}/tests/fixtures\"
yaml_flags="-Ithird_party/libyaml/include -Ithird_party/libyaml/src -DHAVE_CONFIG_H -DYAML_DECLARE_STATIC"
yaml_sources="third_party/libyaml/src/api.c third_party/libyaml/src/dumper.c third_party/libyaml/src/emitter.c third_party/libyaml/src/loader.c third_party/libyaml/src/parser.c third_party/libyaml/src/reader.c third_party/libyaml/src/scanner.c third_party/libyaml/src/writer.c"

run_test()
{
    if [ -n "$test_runner" ]; then
        # The trusted build environment supplies the runner and its arguments.
        # shellcheck disable=SC2086
        $test_runner "$@"
    else
        "$@"
    fi
}

if [ ! -f CMakeLists.txt ] || [ ! -f tests/unit/test_wire.c ]; then
    echo "Run this script from the repository root" >&2
    exit 64
fi

mkdir -p "$build_dir"

yaml_object_dir="$build_dir/libyaml-objects"
yaml_library="$build_dir/libmscpd-libyaml.a"
mkdir -p "$yaml_object_dir"
yaml_objects=
for source in $yaml_sources; do
    object="$yaml_object_dir/$(basename "$source" .c).o"
    # Upstream libyaml is compiled separately from the project's warning policy.
    # shellcheck disable=SC2086
    "$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 $yaml_flags -O2 -c "$source" -o "$object"
    yaml_objects="$yaml_objects $object"
done
# shellcheck disable=SC2086
"$archiver" rcs "$yaml_library" $yaml_objects

# shellcheck disable=SC2086
"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude $yaml_flags -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/config/yaml.c tests/unit/test_yaml_config.c "$yaml_library" -o "$build_dir/mscpd-yaml-config-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Werror src/daemon/shutdown.c tests/unit/test_shutdown.c -o "$build_dir/mscpd-shutdown-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 "$fixture_define" -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/wire/mscp.c src/wire/nisca.c src/wire/scs.c src/wire/tmscp.c src/storage/range.c tests/unit/test_wire.c -o "$build_dir/mscpd-unit-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/wire/tmscp.c tests/unit/test_tmscp_wire.c -o "$build_dir/mscpd-tmscp-wire-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/wire/cluster.c src/wire/dlm.c src/wire/mscp.c src/wire/nisca.c src/wire/scs.c src/wire/quorum_file.c src/wire/decode_main.c -o "$build_dir/mscpd-wire-decode"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/wire/dlm.c src/wire/cluster.c src/wire/quorum_file.c tests/unit/test_cluster_wire.c -o "$build_dir/mscpd-cluster-wire-tests"
"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/wire/dlm.c src/wire/cluster.c src/cluster/initial.c src/cluster/admission.c src/cluster/directory.c src/cluster/directory_store.c src/cluster/join.c src/cluster/quorum.c src/cluster/reconfig.c tests/unit/test_join.c -o "$build_dir/mscpd-cluster-join-tests"
"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/wire/dlm.c tests/unit/test_dlm_wire.c -o "$build_dir/mscpd-dlm-wire-tests"
"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/dlm/resource.c tests/unit/test_dlm_resource.c -o "$build_dir/mscpd-dlm-resource-tests"
"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/wire/dlm.c src/dlm/search.c src/dlm/process.c tests/unit/test_dlm_search.c -o "$build_dir/mscpd-dlm-search-tests"
"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/wire/dlm.c src/dlm/resource.c src/dlm/master.c src/dlm/search.c src/dlm/process.c tests/unit/test_dlm_master.c -Wl,--wrap=memcmp -Wl,--wrap=calloc -o "$build_dir/mscpd-dlm-master-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/storage/ra81.c src/storage/ra81_image.c tests/storage/test_ra81.c -o "$build_dir/mscpd-ra81-tests"
"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/storage/ra81.c src/storage/ra81_image.c tools/ra81.c -o "$build_dir/mscpd-ra81"
"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror -pthread src/storage/backend.c src/storage/block_backend.c src/storage/file_backend.c src/storage/optical_backend.c src/storage/range.c src/daemon/storage_worker.c tests/storage/test_storage.c -o "$build_dir/mscpd-storage-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/storage/backend.c src/storage/block_backend.c src/storage/file_backend.c src/storage/optical_backend.c src/storage/range.c tests/storage/test_block_backend.c -o "$build_dir/mscpd-block-storage-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/storage/backend.c src/storage/block_backend.c src/storage/file_backend.c src/storage/optical_backend.c src/storage/range.c tests/storage/test_optical_backend.c -o "$build_dir/mscpd-optical-storage-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Isrc/tape -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror -pthread src/tape/backend.c src/daemon/tape_worker.c tests/tape/test_tape_backend.c -o "$build_dir/mscpd-tape-backend-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/tape/backend.c tests/tape/test_tape_device_live.c -o "$build_dir/mscpd-tape-device-live-test"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/wire/tmscp.c src/tape/backend.c src/tmscp/target.c tests/protocol/test_tmscp_target.c -o "$build_dir/mscpd-tmscp-target-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/dup/console.c tests/unit/test_dup_console.c -o "$build_dir/mscpd-dup-console-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/dup/console.c src/dup/server.c tests/protocol/test_dup_server.c -o "$build_dir/mscpd-dup-server-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/storage/backend.c src/storage/block_backend.c src/storage/file_backend.c src/storage/optical_backend.c src/storage/range.c tests/storage/test_block_device_live.c -o "$build_dir/mscpd-block-device-live-test"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/storage/backend.c src/storage/block_backend.c src/storage/file_backend.c src/storage/optical_backend.c src/storage/range.c tests/storage/test_optical_device_live.c -o "$build_dir/mscpd-optical-device-live-test"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 "$fixture_define" -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/wire/nisca.c src/net/packet.c src/nisca/authorization.c src/nisca/transport.c tests/protocol/test_nisca_transport.c -o "$build_dir/mscpd-nisca-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/net/packet.c tests/protocol/test_packet_send.c -Wl,--wrap=sendto -Wl,--wrap=write -o "$build_dir/mscpd-packet-send-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/nisca/authorization.c tests/unit/test_authorization.c -o "$build_dir/mscpd-authorization-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/wire/nisca.c src/wire/scs.c src/wire/mscp.c src/scs/directory.c src/scs/session.c src/transfer/engine.c src/storage/range.c src/storage/backend.c src/storage/block_backend.c src/storage/file_backend.c src/storage/optical_backend.c src/mscp/target.c src/mscp/unit_access.c tests/protocol/test_scs_transfer.c -o "$build_dir/mscpd-scs-transfer-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/wire/mscp.c src/storage/range.c src/storage/backend.c src/storage/block_backend.c src/storage/file_backend.c src/storage/optical_backend.c src/mscp/target.c src/mscp/unit_access.c tests/protocol/test_mscp_target.c -o "$build_dir/mscpd-mscp-target-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/mscp/unit_access.c tests/protocol/test_mscp_unit_access.c -o "$build_dir/mscpd-mscp-unit-access-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/wire/mscp.c src/storage/range.c src/storage/backend.c src/storage/block_backend.c src/storage/file_backend.c src/storage/optical_backend.c src/mscp/target.c src/mscp/unit_access.c tests/protocol/test_mscp_multihost.c -o "$build_dir/mscpd-mscp-multihost-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/wire/mscp.c src/wire/nisca.c src/wire/scs.c src/storage/range.c src/storage/backend.c src/storage/block_backend.c src/storage/file_backend.c src/storage/optical_backend.c src/mscp/target.c src/mscp/unit_access.c src/transfer/engine.c tests/integration/test_read_only.c -o "$build_dir/mscpd-read-only-integration-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/wire/mscp.c src/wire/nisca.c src/wire/scs.c src/storage/range.c src/storage/backend.c src/storage/block_backend.c src/storage/file_backend.c src/storage/optical_backend.c src/daemon/storage_worker.c src/mscp/target.c src/mscp/unit_access.c src/transfer/engine.c tests/integration/test_write.c -pthread -o "$build_dir/mscpd-write-integration-tests"

"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror src/wire/base.c src/wire/nisca.c src/net/packet.c src/net/passive_main.c -o "$build_dir/mscpd-nisca-passive"

# shellcheck disable=SC2086
"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude $yaml_flags -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror -pthread src/wire/dlm.c src/wire/cluster.c src/cluster/initial.c src/cluster/admission.c src/cluster/directory.c src/cluster/directory_store.c src/dlm/resource.c src/dlm/master.c src/dlm/search.c src/dlm/process.c src/cluster/join.c src/cluster/quorum.c src/cluster/reconfig.c src/config/yaml.c src/wire/base.c src/wire/mscp.c src/wire/nisca.c src/wire/scs.c src/wire/tmscp.c src/net/packet.c src/nisca/authorization.c src/nisca/transport.c src/scs/directory.c src/scs/session.c src/transfer/engine.c src/storage/range.c src/storage/backend.c src/storage/block_backend.c src/storage/file_backend.c src/storage/optical_backend.c src/tape/backend.c src/daemon/storage_worker.c src/daemon/tape_worker.c src/daemon/shutdown.c src/mscp/target.c src/mscp/unit_access.c src/tmscp/target.c src/dup/console.c src/dup/server.c src/net/active_main.c src/cluster/quorum_io.c src/wire/quorum_file.c "$yaml_library" -o "$build_dir/mscpd-nisca-active"

# shellcheck disable=SC2086
"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Iinclude $yaml_flags -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Werror -pthread src/wire/dlm.c src/wire/cluster.c src/cluster/initial.c src/cluster/admission.c src/cluster/directory.c src/cluster/directory_store.c src/dlm/resource.c src/dlm/master.c src/dlm/search.c src/dlm/process.c src/cluster/join.c src/cluster/quorum.c src/cluster/reconfig.c src/config/yaml.c src/wire/base.c src/wire/mscp.c src/wire/nisca.c src/wire/scs.c src/wire/tmscp.c src/net/packet.c src/nisca/authorization.c src/nisca/transport.c src/scs/directory.c src/scs/session.c src/transfer/engine.c src/storage/range.c src/storage/backend.c src/storage/block_backend.c src/storage/file_backend.c src/storage/optical_backend.c src/tape/backend.c src/daemon/storage_worker.c src/daemon/tape_worker.c src/daemon/shutdown.c src/mscp/target.c src/mscp/unit_access.c src/tmscp/target.c src/dup/console.c src/dup/server.c tests/integration/test_active_multipeer.c src/cluster/quorum_io.c src/wire/quorum_file.c "$yaml_library" -Wl,--wrap=mscpd_packet_send -Wl,--wrap=mscpd_packet_allow_remote -Wl,--wrap=mscpd_packet_rebind_remote -o "$build_dir/mscpd-active-multipeer-tests"

if [ "${MSCPD_BUILD_ONLY:-0}" != 1 ]; then
    run_test "$build_dir/mscpd-yaml-config-tests"
    run_test "$build_dir/mscpd-cluster-join-tests"
    run_test "$build_dir/mscpd-cluster-wire-tests"
    run_test "$build_dir/mscpd-dlm-wire-tests"
    run_test "$build_dir/mscpd-dlm-resource-tests"
    run_test "$build_dir/mscpd-dlm-search-tests"
    run_test "$build_dir/mscpd-dlm-master-tests"
    run_test "$build_dir/mscpd-shutdown-tests"
    run_test "$build_dir/mscpd-unit-tests"
    run_test "$build_dir/mscpd-tmscp-wire-tests"
    run_test "$build_dir/mscpd-ra81-tests"
    if [ -z "$test_runner" ] && command -v python3 >/dev/null 2>&1; then
        python3 tests/integration/ra81_image.py "$build_dir/mscpd-ra81"
    fi
    run_test "$build_dir/mscpd-storage-tests"
    run_test "$build_dir/mscpd-block-storage-tests"
    run_test "$build_dir/mscpd-optical-storage-tests"
    run_test "$build_dir/mscpd-tape-backend-tests"
    run_test "$build_dir/mscpd-tmscp-target-tests"
    run_test "$build_dir/mscpd-dup-console-tests"
    run_test "$build_dir/mscpd-dup-server-tests"
    run_test "$build_dir/mscpd-nisca-tests"
    run_test "$build_dir/mscpd-packet-send-tests"
    run_test "$build_dir/mscpd-authorization-tests"
    run_test "$build_dir/mscpd-scs-transfer-tests"
    run_test "$build_dir/mscpd-mscp-target-tests"
    run_test "$build_dir/mscpd-mscp-unit-access-tests"
    run_test "$build_dir/mscpd-mscp-multihost-tests"
    run_test "$build_dir/mscpd-read-only-integration-tests"
    run_test "$build_dir/mscpd-write-integration-tests"
    run_test "$build_dir/mscpd-active-multipeer-tests"
    run_test "$build_dir/mscpd-wire-decode" frame tests/fixtures/synthetic-nisca-hello.hex
    run_test "$build_dir/mscpd-wire-decode" frame tests/fixtures/synthetic-scs-connect.hex
    run_test "$build_dir/mscpd-wire-decode" mscp tests/fixtures/synthetic-mscp-gtunt-command.hex
    run_test "$build_dir/mscpd-wire-decode" mscp tests/fixtures/synthetic-mscp-gtunt-end-v73.hex
    run_test "$build_dir/mscpd-wire-decode" block-lp tests/fixtures/synthetic-read-datwm-lp-header.hex
    run_test "$build_dir/mscpd-wire-decode" ppd tests/fixtures/synthetic-ppd-start-v15.hex
    run_test "$build_dir/mscpd-nisca-active" --config "$project_dir/tests/fixtures/mscpd-file-optical-tape.yaml" --validate-config-only
fi

if command -v readelf >/dev/null 2>&1; then
    readelf -h "$build_dir/mscpd-unit-tests"
    readelf -h "$build_dir/mscpd-nisca-active"
fi
