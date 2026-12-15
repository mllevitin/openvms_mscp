# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.

cmake_minimum_required(VERSION 3.16)

project(mscpd VERSION 0.1.0 LANGUAGES C)

include(CTest)
include(CheckCSourceCompiles)
include(GNUInstallDirs)
include(cmake/CompilerWarnings.cmake)

find_package(Threads REQUIRED)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(MSCPD_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)
option(MSCPD_ENABLE_SANITIZERS "Enable ASan and UBSan for host testing" OFF)
option(MSCPD_BUILD_LAB_RUNTIME "Build a separate runtime with test fault injection" OFF)

add_compile_definitions(_POSIX_C_SOURCE=200809L _FILE_OFFSET_BITS=64)
# NetBSD hides flock(), BPF and interface declarations under _POSIX_C_SOURCE.
if(CMAKE_SYSTEM_NAME STREQUAL "NetBSD")
  add_compile_definitions(_NETBSD_SOURCE)
endif()

set(CMAKE_REQUIRED_DEFINITIONS -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64)
check_c_source_compiles(
  "#include <limits.h>
   #include <stdint.h>
   #include <sys/types.h>
   _Static_assert(CHAR_BIT == 8, \"8-bit bytes are required\");
   _Static_assert(sizeof(uint16_t) == 2, \"16-bit uint16_t is required\");
   _Static_assert(sizeof(uint32_t) == 4, \"32-bit uint32_t is required\");
   _Static_assert(sizeof(uint64_t) == 8, \"64-bit uint64_t is required\");
   _Static_assert(sizeof(off_t) >= 8, \"off_t must be at least 64 bits\");
   int main(void) { return 0; }"
  MSCPD_PLATFORM_ABI_OK
)
if(NOT MSCPD_PLATFORM_ABI_OK)
  message(FATAL_ERROR "The platform does not meet the byte width, fixed-width integer, or off_t requirements")
endif()

set(MSCPD_SYSTEMD_UNIT_DIR "lib/systemd/system"
  CACHE PATH "systemd unit directory relative to the installation prefix")
set(MSCPD_SYSUSERS_DIR "lib/sysusers.d"
  CACHE PATH "systemd-sysusers directory relative to the installation prefix")
set(MSCPD_TMPFILES_DIR "lib/tmpfiles.d"
  CACHE PATH "systemd-tmpfiles directory relative to the installation prefix")
configure_file(packaging/mscpd.service.in packaging/mscpd.service @ONLY)

add_library(mscpd_libyaml STATIC
  third_party/libyaml/src/api.c
  third_party/libyaml/src/dumper.c
  third_party/libyaml/src/emitter.c
  third_party/libyaml/src/loader.c
  third_party/libyaml/src/parser.c
  third_party/libyaml/src/reader.c
  third_party/libyaml/src/scanner.c
  third_party/libyaml/src/writer.c
)
target_include_directories(mscpd_libyaml
  PUBLIC third_party/libyaml/include
  PRIVATE third_party/libyaml/src)
target_compile_definitions(mscpd_libyaml PRIVATE HAVE_CONFIG_H)
target_compile_definitions(mscpd_libyaml PUBLIC YAML_DECLARE_STATIC)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
  # Project analyzer findings must not be obscured by diagnostics from the
  # unmodified vendored dependency.
  target_compile_options(mscpd_libyaml PRIVATE -fno-analyzer)
endif()
mscpd_set_sanitizers(mscpd_libyaml)

add_library(mscpd_config STATIC src/config/yaml.c)
target_include_directories(mscpd_config PUBLIC include)
target_link_libraries(mscpd_config PUBLIC mscpd_libyaml)
mscpd_set_warnings(mscpd_config)
mscpd_set_sanitizers(mscpd_config)

add_library(mscpd_wire STATIC
  src/wire/base.c
  src/wire/cluster.c
  src/wire/quorum_file.c
  src/wire/dlm.c
  src/wire/mscp.c
  src/wire/nisca.c
  src/wire/scs.c
  src/wire/tmscp.c
)
target_include_directories(mscpd_wire PUBLIC include)
mscpd_set_warnings(mscpd_wire)
mscpd_set_sanitizers(mscpd_wire)

add_library(mscpd_net STATIC src/net/packet.c)
target_include_directories(mscpd_net PUBLIC include)
mscpd_set_warnings(mscpd_net)
mscpd_set_sanitizers(mscpd_net)

add_library(mscpd_nisca STATIC src/nisca/authorization.c src/nisca/transport.c)
target_include_directories(mscpd_nisca PUBLIC include)
target_link_libraries(mscpd_nisca PUBLIC mscpd_wire mscpd_net)
mscpd_set_warnings(mscpd_nisca)
mscpd_set_sanitizers(mscpd_nisca)

add_library(mscpd_cluster STATIC src/cluster/initial.c src/cluster/join.c src/cluster/quorum.c src/cluster/quorum_io.c src/cluster/reconfig.c src/cluster/admission.c src/cluster/directory.c src/cluster/directory_store.c)
target_include_directories(mscpd_cluster PUBLIC include)
target_link_libraries(mscpd_cluster PUBLIC mscpd_wire Threads::Threads)
mscpd_set_warnings(mscpd_cluster)
mscpd_set_sanitizers(mscpd_cluster)

add_library(mscpd_dlm STATIC src/dlm/resource.c src/dlm/master.c src/dlm/search.c src/dlm/process.c)
target_link_libraries(mscpd_dlm PUBLIC mscpd_wire)
target_include_directories(mscpd_dlm PUBLIC include)
mscpd_set_warnings(mscpd_dlm)
mscpd_set_sanitizers(mscpd_dlm)

add_library(mscpd_scs STATIC
  src/scs/directory.c
  src/scs/session.c
)
target_include_directories(mscpd_scs PUBLIC include)
target_link_libraries(mscpd_scs PUBLIC mscpd_wire)
mscpd_set_warnings(mscpd_scs)
mscpd_set_sanitizers(mscpd_scs)

add_library(mscpd_dup STATIC src/dup/console.c src/dup/server.c)
target_include_directories(mscpd_dup PUBLIC include)
mscpd_set_warnings(mscpd_dup)
mscpd_set_sanitizers(mscpd_dup)

add_library(mscpd_transfer STATIC src/transfer/engine.c)
target_include_directories(mscpd_transfer PUBLIC include)
target_link_libraries(mscpd_transfer PUBLIC mscpd_wire)
mscpd_set_warnings(mscpd_transfer)
mscpd_set_sanitizers(mscpd_transfer)

add_library(mscpd_storage STATIC
  src/storage/backend.c
  src/storage/file_backend.c
  src/storage/range.c
  src/storage/ra81.c
  src/storage/ra81_image.c
)
# Block and optical devices use Linux ioctls; elsewhere only file images work.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_sources(mscpd_storage PRIVATE
    src/storage/block_backend.c
    src/storage/optical_backend.c)
endif()
target_include_directories(mscpd_storage PUBLIC include)
target_link_libraries(mscpd_storage PUBLIC mscpd_wire)
mscpd_set_warnings(mscpd_storage)
mscpd_set_sanitizers(mscpd_storage)

add_executable(mscpd-ra81 tools/ra81.c)
target_link_libraries(mscpd-ra81 PRIVATE mscpd_storage)
mscpd_set_warnings(mscpd-ra81)
mscpd_set_sanitizers(mscpd-ra81)

# Developer benchmark. Build explicitly to keep it out of the runtime package.
add_executable(mscpd-profile-file EXCLUDE_FROM_ALL tools/profile_file_io.c)
target_link_libraries(mscpd-profile-file PRIVATE mscpd_daemon)
mscpd_set_warnings(mscpd-profile-file)
mscpd_set_sanitizers(mscpd-profile-file)

add_library(mscpd_tape STATIC src/tape/backend.c)
target_include_directories(mscpd_tape PUBLIC include)
mscpd_set_warnings(mscpd_tape)
mscpd_set_sanitizers(mscpd_tape)

add_library(mscpd_mscp STATIC src/mscp/target.c src/mscp/unit_access.c)
target_include_directories(mscpd_mscp PUBLIC include)
target_link_libraries(mscpd_mscp PUBLIC mscpd_wire mscpd_storage)
mscpd_set_warnings(mscpd_mscp)
mscpd_set_sanitizers(mscpd_mscp)

add_library(mscpd_tmscp STATIC src/tmscp/target.c)
target_include_directories(mscpd_tmscp PUBLIC include)
target_link_libraries(mscpd_tmscp PUBLIC mscpd_wire mscpd_tape)
mscpd_set_warnings(mscpd_tmscp)
mscpd_set_sanitizers(mscpd_tmscp)

add_library(mscpd_daemon STATIC
  src/daemon/storage_worker.c
  src/daemon/tape_worker.c
  src/daemon/shutdown.c
)
target_include_directories(mscpd_daemon PUBLIC include)
target_link_libraries(mscpd_daemon PUBLIC mscpd_storage mscpd_tape Threads::Threads)
mscpd_set_warnings(mscpd_daemon)
mscpd_set_sanitizers(mscpd_daemon)

add_executable(mscpd-wire-decode src/wire/decode_main.c)
target_link_libraries(mscpd-wire-decode PRIVATE mscpd_wire)
mscpd_set_warnings(mscpd-wire-decode)
mscpd_set_sanitizers(mscpd-wire-decode)

add_executable(mscpd-nisca-passive src/net/passive_main.c)
target_link_libraries(mscpd-nisca-passive PRIVATE mscpd_net mscpd_wire)
mscpd_set_warnings(mscpd-nisca-passive)
mscpd_set_sanitizers(mscpd-nisca-passive)

# The integration test includes the active daemon source directly.
set_property(SOURCE src/net/active_main.c tests/integration/test_active_multipeer.c
  APPEND PROPERTY COMPILE_DEFINITIONS "$<$<CONFIG:Debug>:MSCPD_FRAME_TRACE>")

add_executable(mscpd-nisca-active src/net/active_main.c)
target_link_libraries(mscpd-nisca-active PRIVATE
  mscpd_cluster mscpd_dlm
  mscpd_config
  mscpd_nisca
  mscpd_scs
  mscpd_dup
  mscpd_net
  mscpd_wire
  mscpd_mscp
  mscpd_tmscp
  mscpd_transfer
  mscpd_daemon
  mscpd_storage
  Threads::Threads
)
mscpd_set_warnings(mscpd-nisca-active)
mscpd_set_sanitizers(mscpd-nisca-active)

if(MSCPD_BUILD_LAB_RUNTIME)
  add_executable(mscpd-nisca-active-lab src/net/active_main.c tests/lab/packet_fault.c tests/lab/storage_fault.c tests/lab/receive_fault.c)
  target_link_libraries(mscpd-nisca-active-lab PRIVATE mscpd_cluster mscpd_dlm mscpd_config mscpd_nisca mscpd_scs mscpd_dup
    mscpd_net mscpd_wire mscpd_mscp mscpd_tmscp mscpd_transfer mscpd_daemon mscpd_storage mscpd_tape Threads::Threads)
  target_link_options(mscpd-nisca-active-lab PRIVATE
    "-Wl,--wrap=mscpd_packet_send"
    "-Wl,--wrap=mscpd_packet_receive"
    "-Wl,--wrap=mscpd_storage_open"
    "-Wl,--wrap=mscpd_storage_open_config"
    "-Wl,--wrap=mscpd_transfer_start_receive"
    "-Wl,--wrap=mscpd_transfer_receive_segment")
  mscpd_set_warnings(mscpd-nisca-active-lab)
  mscpd_set_sanitizers(mscpd-nisca-active-lab)
endif()

install(TARGETS mscpd-nisca-active mscpd-nisca-passive
  RUNTIME DESTINATION ${CMAKE_INSTALL_SBINDIR})
install(TARGETS mscpd-wire-decode mscpd-ra81 RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/packaging/mscpd.service"
  DESTINATION ${MSCPD_SYSTEMD_UNIT_DIR})
install(FILES packaging/mscpd.sysusers
  DESTINATION ${MSCPD_SYSUSERS_DIR} RENAME mscpd.conf)
install(FILES packaging/mscpd.tmpfiles
  DESTINATION ${MSCPD_TMPFILES_DIR} RENAME mscpd.conf)
install(FILES configs/mscpd.yaml.example
  DESTINATION ${CMAKE_INSTALL_DOCDIR}/examples)
install(FILES configs/mscpd-service.yaml.example
  DESTINATION ${CMAKE_INSTALL_DOCDIR}/examples)
install(FILES third_party/libyaml/License
  DESTINATION ${CMAKE_INSTALL_DOCDIR}/licenses RENAME libyaml-LICENSE)
install(FILES packaging/mscpd-write.conf.example
  DESTINATION ${CMAKE_INSTALL_DOCDIR}/examples)
install(FILES README.md LICENSE NOTICE docs/ARCHITECTURE.md docs/CONFIGURATION.md
  docs/RA81_RCT.md docs/HISTORY.md docs/OPERATIONS.md docs/COMPOSE.md docs/CLUSTER_LOCKING.md docs/TODO.md
  DESTINATION ${CMAKE_INSTALL_DOCDIR})
install(FILES docs/screenshots/show-cluster.svg docs/screenshots/show-device.svg
  docs/screenshots/hsc-console.svg
  DESTINATION ${CMAKE_INSTALL_DOCDIR}/docs/screenshots)

if(BUILD_TESTING)
  add_executable(mscpd-quorum-io-tests tests/unit/test_quorum_io.c)
  target_link_libraries(mscpd-quorum-io-tests PRIVATE mscpd_cluster)
  mscpd_set_warnings(mscpd-quorum-io-tests)
  mscpd_set_sanitizers(mscpd-quorum-io-tests)
  add_test(NAME quorum-disk-io COMMAND mscpd-quorum-io-tests)

  add_executable(mscpd-cluster-join-tests tests/unit/test_join.c)
  target_link_libraries(mscpd-cluster-join-tests PRIVATE mscpd_cluster)
  mscpd_set_warnings(mscpd-cluster-join-tests)
  mscpd_set_sanitizers(mscpd-cluster-join-tests)
  add_test(NAME cluster-join COMMAND mscpd-cluster-join-tests)

  add_executable(mscpd-cluster-wire-tests tests/unit/test_cluster_wire.c)
  target_link_libraries(mscpd-cluster-wire-tests PRIVATE mscpd_wire)
  mscpd_set_warnings(mscpd-cluster-wire-tests)
  mscpd_set_sanitizers(mscpd-cluster-wire-tests)
  add_test(NAME cluster-wire COMMAND mscpd-cluster-wire-tests)
  add_test(NAME quorum-disk-reader COMMAND sh
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/test_quorum_disk_reader.sh $<TARGET_FILE:mscpd-wire-decode>)


  add_executable(mscpd-dlm-resource-tests tests/unit/test_dlm_resource.c)
  target_link_libraries(mscpd-dlm-resource-tests PRIVATE mscpd_dlm)
  mscpd_set_warnings(mscpd-dlm-resource-tests)
  mscpd_set_sanitizers(mscpd-dlm-resource-tests)
  add_test(NAME dlm-resource COMMAND mscpd-dlm-resource-tests)

  add_executable(mscpd-dlm-search-tests tests/unit/test_dlm_search.c)
  target_link_libraries(mscpd-dlm-search-tests PRIVATE mscpd_dlm)
  mscpd_set_warnings(mscpd-dlm-search-tests)
  mscpd_set_sanitizers(mscpd-dlm-search-tests)
  add_test(NAME dlm-search COMMAND mscpd-dlm-search-tests)

  add_executable(mscpd-dlm-master-tests tests/unit/test_dlm_master.c)
  target_link_libraries(mscpd-dlm-master-tests PRIVATE mscpd_dlm)
  target_link_options(mscpd-dlm-master-tests PRIVATE "-Wl,--wrap=memcmp" "-Wl,--wrap=calloc")
  mscpd_set_warnings(mscpd-dlm-master-tests)
  mscpd_set_sanitizers(mscpd-dlm-master-tests)
  add_test(NAME dlm-master COMMAND mscpd-dlm-master-tests)

  add_executable(mscpd-dlm-wire-tests tests/unit/test_dlm_wire.c)
  target_link_libraries(mscpd-dlm-wire-tests PRIVATE mscpd_wire)
  mscpd_set_warnings(mscpd-dlm-wire-tests)
  mscpd_set_sanitizers(mscpd-dlm-wire-tests)
  add_test(NAME dlm-wire COMMAND mscpd-dlm-wire-tests)

  add_test(
    NAME service-yaml-packaging
    COMMAND /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/test_yaml_service.sh
      ${CMAKE_CURRENT_BINARY_DIR}/packaging/mscpd.service
      ${CMAKE_INSTALL_FULL_SBINDIR}/mscpd-nisca-active
  )
  add_test(
    NAME service-yaml-preflight
    COMMAND /bin/sh
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/test_yaml_service_preflight.sh
      $<TARGET_FILE:mscpd-nisca-active>
      ${CMAKE_CURRENT_SOURCE_DIR}/configs/mscpd-service.yaml.example
  )

  add_executable(mscpd-yaml-config-tests tests/unit/test_yaml_config.c)
  target_link_libraries(mscpd-yaml-config-tests PRIVATE mscpd_config)
  mscpd_set_warnings(mscpd-yaml-config-tests)
  mscpd_set_sanitizers(mscpd-yaml-config-tests)
  add_test(NAME yaml-config COMMAND mscpd-yaml-config-tests)

  add_executable(mscpd-tmscp-wire-tests tests/unit/test_tmscp_wire.c)
  target_link_libraries(mscpd-tmscp-wire-tests PRIVATE mscpd_wire)
  mscpd_set_warnings(mscpd-tmscp-wire-tests)
  mscpd_set_sanitizers(mscpd-tmscp-wire-tests)
  add_test(NAME tmscp-wire COMMAND mscpd-tmscp-wire-tests)

  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(mscpd-tape-backend-tests tests/tape/test_tape_backend.c)
    target_include_directories(mscpd-tape-backend-tests PRIVATE src/tape)
    target_link_libraries(mscpd-tape-backend-tests PRIVATE mscpd_tape mscpd_daemon)
    mscpd_set_warnings(mscpd-tape-backend-tests)
    mscpd_set_sanitizers(mscpd-tape-backend-tests)
    add_test(NAME tape-backend COMMAND mscpd-tape-backend-tests)

    # Built but never registered with CTest: it requires an explicitly named
    # empty physical non-rewinding tape drive and performs no positioning I/O.
    add_executable(mscpd-tape-device-live-test
      tests/tape/test_tape_device_live.c)
    target_link_libraries(mscpd-tape-device-live-test PRIVATE mscpd_tape)
    mscpd_set_warnings(mscpd-tape-device-live-test)
    mscpd_set_sanitizers(mscpd-tape-device-live-test)
  endif()

  add_executable(mscpd-tmscp-target-tests tests/protocol/test_tmscp_target.c)
  target_link_libraries(mscpd-tmscp-target-tests PRIVATE mscpd_tmscp)
  mscpd_set_warnings(mscpd-tmscp-target-tests)
  mscpd_set_sanitizers(mscpd-tmscp-target-tests)
  add_test(NAME tmscp-target COMMAND mscpd-tmscp-target-tests)

  add_executable(mscpd-dup-console-tests tests/unit/test_dup_console.c)
  target_link_libraries(mscpd-dup-console-tests PRIVATE mscpd_dup)
  mscpd_set_warnings(mscpd-dup-console-tests)
  mscpd_set_sanitizers(mscpd-dup-console-tests)
  add_test(NAME dup-console COMMAND mscpd-dup-console-tests)

  add_executable(mscpd-dup-server-tests tests/protocol/test_dup_server.c)
  target_link_libraries(mscpd-dup-server-tests PRIVATE mscpd_dup)
  mscpd_set_warnings(mscpd-dup-server-tests)
  mscpd_set_sanitizers(mscpd-dup-server-tests)
  add_test(NAME dup-server COMMAND mscpd-dup-server-tests)

  add_executable(mscpd-shutdown-tests tests/unit/test_shutdown.c)
  target_link_libraries(mscpd-shutdown-tests PRIVATE mscpd_daemon)
  mscpd_set_warnings(mscpd-shutdown-tests)
  mscpd_set_sanitizers(mscpd-shutdown-tests)
  add_test(NAME shutdown-policy COMMAND mscpd-shutdown-tests)

  add_executable(mscpd-lab-fault-tests tests/lab/packet_fault.c tests/lab/test_packet_fault.c)
  target_link_libraries(mscpd-lab-fault-tests PRIVATE mscpd_wire)
  mscpd_set_warnings(mscpd-lab-fault-tests)
  mscpd_set_sanitizers(mscpd-lab-fault-tests)
  add_test(NAME lab-fault-shim COMMAND mscpd-lab-fault-tests)
  set_tests_properties(lab-fault-shim PROPERTIES TIMEOUT 15)

  add_executable(mscpd-lab-storage-fault-tests tests/lab/storage_fault.c tests/lab/test_storage_fault.c)
  target_link_libraries(mscpd-lab-storage-fault-tests PRIVATE mscpd_storage)
  mscpd_set_warnings(mscpd-lab-storage-fault-tests)
  mscpd_set_sanitizers(mscpd-lab-storage-fault-tests)
  add_test(NAME lab-storage-fault-shim COMMAND mscpd-lab-storage-fault-tests)
  set_tests_properties(lab-storage-fault-shim PROPERTIES TIMEOUT 15)

  add_executable(mscpd-lab-receive-fault-tests tests/lab/receive_fault.c tests/lab/test_receive_fault.c)
  target_link_libraries(mscpd-lab-receive-fault-tests PRIVATE mscpd_transfer mscpd_wire)
  target_link_options(mscpd-lab-receive-fault-tests PRIVATE "-Wl,--wrap=mscpd_transfer_start_receive" "-Wl,--wrap=mscpd_transfer_receive_segment")
  mscpd_set_warnings(mscpd-lab-receive-fault-tests)
  mscpd_set_sanitizers(mscpd-lab-receive-fault-tests)
  add_test(NAME lab-receive-fault-shim COMMAND mscpd-lab-receive-fault-tests)
  set_tests_properties(lab-receive-fault-shim PROPERTIES TIMEOUT 15)

  add_executable(mscpd-unit-tests tests/unit/test_wire.c)
  target_link_libraries(mscpd-unit-tests PRIVATE mscpd_wire mscpd_storage)
  target_compile_definitions(
    mscpd-unit-tests
    PRIVATE MSCPD_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
  )
  mscpd_set_warnings(mscpd-unit-tests)
  mscpd_set_sanitizers(mscpd-unit-tests)

  add_executable(mscpd-ra81-tests tests/storage/test_ra81.c)
  target_link_libraries(mscpd-ra81-tests PRIVATE mscpd_storage)
  mscpd_set_warnings(mscpd-ra81-tests)
  mscpd_set_sanitizers(mscpd-ra81-tests)
  add_test(NAME ra81-rct COMMAND mscpd-ra81-tests)
  find_program(MSCPD_PYTHON3 python3)
  if(MSCPD_PYTHON3 AND NOT CMAKE_CROSSCOMPILING)
    add_test(NAME ra81-image COMMAND ${MSCPD_PYTHON3}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ra81_image.py $<TARGET_FILE:mscpd-ra81>)
  endif()

  add_executable(mscpd-storage-tests tests/storage/test_storage.c)
  target_link_libraries(mscpd-storage-tests PRIVATE mscpd_daemon mscpd_storage Threads::Threads)
  mscpd_set_warnings(mscpd-storage-tests)
  mscpd_set_sanitizers(mscpd-storage-tests)

  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(mscpd-block-storage-tests tests/storage/test_block_backend.c)
    target_link_libraries(mscpd-block-storage-tests PRIVATE mscpd_storage)
    mscpd_set_warnings(mscpd-block-storage-tests)
    mscpd_set_sanitizers(mscpd-block-storage-tests)
    add_test(NAME block-storage-backend COMMAND mscpd-block-storage-tests)

    add_executable(mscpd-optical-storage-tests
      tests/storage/test_optical_backend.c)
    target_link_libraries(mscpd-optical-storage-tests PRIVATE mscpd_storage)
    mscpd_set_warnings(mscpd-optical-storage-tests)
    mscpd_set_sanitizers(mscpd-optical-storage-tests)
    add_test(NAME optical-storage-backend COMMAND mscpd-optical-storage-tests)

    # Built but never registered with CTest: it requires an explicit disposable
    # Linux loop device and a destructive command-line acknowledgement.
    add_executable(mscpd-block-device-live-test
      tests/storage/test_block_device_live.c)
    target_link_libraries(mscpd-block-device-live-test PRIVATE mscpd_storage)
    mscpd_set_warnings(mscpd-block-device-live-test)
    mscpd_set_sanitizers(mscpd-block-device-live-test)

    # Built but never registered with CTest: it requires an explicit physical
    # optical device with inserted media and performs read-only I/O.
    add_executable(mscpd-optical-device-live-test
      tests/storage/test_optical_device_live.c)
    target_link_libraries(mscpd-optical-device-live-test PRIVATE mscpd_storage)
    mscpd_set_warnings(mscpd-optical-device-live-test)
    mscpd_set_sanitizers(mscpd-optical-device-live-test)
  endif()

  if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|NetBSD)$")
    add_executable(mscpd-packet-send-tests tests/protocol/test_packet_send.c)
    target_link_libraries(mscpd-packet-send-tests PRIVATE mscpd_net)
    target_link_options(mscpd-packet-send-tests PRIVATE
      "$<$<PLATFORM_ID:Linux>:-Wl,--wrap=sendto>"
      "$<$<PLATFORM_ID:NetBSD>:-Wl,--wrap=write>")
    mscpd_set_warnings(mscpd-packet-send-tests)
    mscpd_set_sanitizers(mscpd-packet-send-tests)
    add_test(NAME packet-send COMMAND mscpd-packet-send-tests)
  endif()

  add_executable(mscpd-nisca-tests tests/protocol/test_nisca_transport.c)
  target_link_libraries(mscpd-nisca-tests PRIVATE mscpd_nisca mscpd_net mscpd_wire)
  target_compile_definitions(
    mscpd-nisca-tests
    PRIVATE MSCPD_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
  )
  mscpd_set_warnings(mscpd-nisca-tests)
  mscpd_set_sanitizers(mscpd-nisca-tests)

  add_executable(mscpd-scs-transfer-tests tests/protocol/test_scs_transfer.c)
  target_link_libraries(mscpd-scs-transfer-tests PRIVATE mscpd_scs mscpd_transfer mscpd_wire mscpd_mscp)
  mscpd_set_warnings(mscpd-scs-transfer-tests)
  mscpd_set_sanitizers(mscpd-scs-transfer-tests)

  add_executable(mscpd-mscp-target-tests tests/protocol/test_mscp_target.c)
  target_link_libraries(mscpd-mscp-target-tests PRIVATE mscpd_mscp mscpd_wire mscpd_storage)
  mscpd_set_warnings(mscpd-mscp-target-tests)
  mscpd_set_sanitizers(mscpd-mscp-target-tests)

  add_executable(mscpd-mscp-unit-access-tests
    tests/protocol/test_mscp_unit_access.c
  )
  target_link_libraries(mscpd-mscp-unit-access-tests PRIVATE mscpd_mscp)
  mscpd_set_warnings(mscpd-mscp-unit-access-tests)
  mscpd_set_sanitizers(mscpd-mscp-unit-access-tests)

  add_executable(mscpd-mscp-multihost-tests
    tests/protocol/test_mscp_multihost.c
  )
  target_link_libraries(mscpd-mscp-multihost-tests PRIVATE
    mscpd_mscp mscpd_wire mscpd_storage)
  mscpd_set_warnings(mscpd-mscp-multihost-tests)
  mscpd_set_sanitizers(mscpd-mscp-multihost-tests)

  add_executable(mscpd-read-only-integration-tests
    tests/integration/test_read_only.c
  )
  target_link_libraries(mscpd-read-only-integration-tests PRIVATE
    mscpd_mscp
    mscpd_transfer
    mscpd_storage
    mscpd_wire
  )
  mscpd_set_warnings(mscpd-read-only-integration-tests)
  mscpd_set_sanitizers(mscpd-read-only-integration-tests)

  add_executable(mscpd-write-integration-tests tests/integration/test_write.c)
  target_link_libraries(mscpd-write-integration-tests PRIVATE
    mscpd_mscp mscpd_transfer mscpd_daemon mscpd_storage mscpd_wire Threads::Threads)
  mscpd_set_warnings(mscpd-write-integration-tests)
  mscpd_set_sanitizers(mscpd-write-integration-tests)
  add_test(NAME write-integration COMMAND mscpd-write-integration-tests)
  set_tests_properties(write-integration PROPERTIES TIMEOUT 30)

  add_executable(mscpd-active-multipeer-tests
    tests/integration/test_active_multipeer.c
  )
  target_link_libraries(mscpd-active-multipeer-tests PRIVATE
    mscpd_cluster mscpd_dlm mscpd_config mscpd_nisca mscpd_scs mscpd_dup mscpd_net mscpd_wire mscpd_mscp
    mscpd_tmscp mscpd_transfer mscpd_daemon mscpd_storage mscpd_tape Threads::Threads)
  target_link_options(mscpd-active-multipeer-tests PRIVATE
    "-Wl,--wrap=mscpd_packet_send"
    "-Wl,--wrap=mscpd_packet_allow_remote"
    "-Wl,--wrap=mscpd_packet_rebind_remote")
  mscpd_set_warnings(mscpd-active-multipeer-tests)
  mscpd_set_sanitizers(mscpd-active-multipeer-tests)
  add_test(NAME active-multipeer COMMAND mscpd-active-multipeer-tests)
  add_test(NAME frame-trace-build-mode COMMAND ${CMAKE_COMMAND}
    -Ddaemon=$<TARGET_FILE:mscpd-nisca-active> -Dexpect_trace=$<CONFIG:Debug>
    -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/check_frame_trace.cmake)

  add_test(NAME unit-wire COMMAND mscpd-unit-tests)
  add_test(NAME storage-backend COMMAND mscpd-storage-tests)
  add_test(NAME nisca-transport COMMAND mscpd-nisca-tests)
  add_executable(mscpd-authorization-tests tests/unit/test_authorization.c)
  target_link_libraries(mscpd-authorization-tests PRIVATE mscpd_nisca)
  mscpd_set_warnings(mscpd-authorization-tests)
  mscpd_set_sanitizers(mscpd-authorization-tests)
  add_test(NAME nisca-authorization COMMAND mscpd-authorization-tests)
  add_test(NAME scs-transfer COMMAND mscpd-scs-transfer-tests)
  add_test(NAME mscp-target COMMAND mscpd-mscp-target-tests)
  add_test(NAME mscp-unit-access COMMAND mscpd-mscp-unit-access-tests)
  add_test(NAME mscp-multihost COMMAND mscpd-mscp-multihost-tests)
  add_test(NAME read-only-integration COMMAND mscpd-read-only-integration-tests)
  add_test(
    NAME cli-hello
    COMMAND mscpd-wire-decode frame ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/synthetic-nisca-hello.hex
  )
  set_tests_properties(cli-hello PROPERTIES PASS_REGULAR_EXPRESSION "CC type=HELLO.*version=1.5")
  add_test(
    NAME cli-connect
    COMMAND mscpd-wire-decode frame ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/synthetic-scs-connect.hex
  )
  set_tests_properties(cli-connect PROPERTIES PASS_REGULAR_EXPRESSION "SCS type=CON_REQ.*MSCP\\$DISK")
  add_test(
    NAME cli-mscp
    COMMAND mscpd-wire-decode mscp ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/synthetic-mscp-gtunt-command.hex
  )
  set_tests_properties(cli-mscp PROPERTIES PASS_REGULAR_EXPRESSION "MSCP opcode=GTUNT.*cmd_ref=0x00040001")
  add_test(
    NAME cli-gtunt-end
    COMMAND mscpd-wire-decode mscp ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/synthetic-mscp-gtunt-end-v73.hex
  )
  set_tests_properties(cli-gtunt-end PROPERTIES PASS_REGULAR_EXPRESSION "MSCP opcode=GTUNT.*end=1.*length=52")
  add_test(
    NAME cli-block-lp
    COMMAND mscpd-wire-decode block-lp ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/synthetic-read-datwm-lp-header.hex
  )
  set_tests_properties(cli-block-lp PROPERTIES PASS_REGULAR_EXPRESSION "PPC opcode=SNT_DATWM_LP.*xct_len=512")
  add_test(
    NAME cli-active-yaml-config
    COMMAND mscpd-nisca-active
      --config ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/mscpd-mixed.yaml
      --validate-config-only
  )
  set_tests_properties(cli-active-yaml-config PROPERTIES
    PASS_REGULAR_EXPRESSION "config_valid=1 peer_mode=cluster peers=0 peer_limit=3 disk_units=3 tape_units=0 network_opened=0 image_opened=0"
  )
  add_test(
    NAME cli-active-service-yaml-example
    COMMAND mscpd-nisca-active
      --config ${CMAKE_CURRENT_SOURCE_DIR}/configs/mscpd-service.yaml.example
      --validate-config-only
  )
  set_tests_properties(cli-active-service-yaml-example PROPERTIES
    PASS_REGULAR_EXPRESSION "config_valid=1 peer_mode=cluster peers=0 peer_limit=8 disk_units=2 tape_units=0 network_opened=0 image_opened=0"
  )
  add_test(
    NAME cli-active-mixed-device-yaml-example
    COMMAND mscpd-nisca-active
      --config ${CMAKE_CURRENT_SOURCE_DIR}/configs/mscpd.yaml.example
      --validate-config-only
  )
  set_tests_properties(cli-active-mixed-device-yaml-example PROPERTIES
    PASS_REGULAR_EXPRESSION "config_valid=1 peer_mode=cluster peers=0 peer_limit=3 disk_units=2 tape_units=1 network_opened=0 image_opened=0"
  )
  add_test(
    NAME cli-active-file-optical-tape-yaml
    COMMAND mscpd-nisca-active
      --config ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/mscpd-file-optical-tape.yaml
      --validate-config-only
  )
  set_tests_properties(cli-active-file-optical-tape-yaml PROPERTIES
    PASS_REGULAR_EXPRESSION "config_valid=1 peer_mode=cluster peers=0 peer_limit=3 disk_units=2 tape_units=1 network_opened=0 image_opened=0"
  )
  add_test(
    NAME cli-active-two-peer-options
    COMMAND mscpd-nisca-active
      --interface no-such-if
      --group 42
      --scs-system-id=21:00:00:00:00:00
      --remote-mac 02:00:00:00:00:02
      --remote-system 02:00:00:00:00:12
      --remote-scs-system 02:00:00:00:00:22
      --remote2-mac 02:00:00:00:00:03
      --remote2-system 02:00:00:00:00:13
      --remote2-scs-system 02:00:00:00:00:23
      --node-name HSC001
      --cluster-password-file /nonexistent/mscpd-test-password
      --duration-ms 1000
      --mscp-read-write
      --writable-image /nonexistent/mscpd-test.img
      --allocation-class 42
      --controller-profile cmdnas-hsc
      --active-confirmed
      --validate-config-only
  )
  set_tests_properties(cli-active-two-peer-options PROPERTIES
    PASS_REGULAR_EXPRESSION "config_valid=1 peer_mode=static peers=2 peer_limit=2 disk_units=1 tape_units=0 network_opened=0 image_opened=0"
  )
  add_test(
    NAME cli-active-service-options
    COMMAND mscpd-nisca-active
      --interface no-such-if
      --group 42
      --scs-system-id=
      --accept-cluster-peers 8
      --node-name HSC001
      --cluster-password-file /nonexistent/mscpd-password
      --run-forever
      --mscp-read-only
      --read-only-image /nonexistent/mscpd.img
      --allocation-class 1
      --controller-profile cmdnas-hsc
      --active-confirmed
      --validate-config-only
  )
  set_tests_properties(cli-active-service-options PROPERTIES
    PASS_REGULAR_EXPRESSION "config_valid=1 peer_mode=cluster peers=0 peer_limit=8 disk_units=1 tape_units=0 network_opened=0 image_opened=0"
  )
endif()

set(CPACK_GENERATOR "TGZ")
set(CPACK_PACKAGE_NAME "mscpd")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
  "Standalone Ethernet MSCP server for the accepted VMS profile")
set(CPACK_PACKAGE_FILE_NAME
  "${CPACK_PACKAGE_NAME}-${CPACK_PACKAGE_VERSION}-${CMAKE_SYSTEM_PROCESSOR}")
set(CPACK_PACKAGING_INSTALL_PREFIX "/")
set(CPACK_SET_DESTDIR ON)
set(CPACK_STRIP_FILES OFF)
include(CPack)
