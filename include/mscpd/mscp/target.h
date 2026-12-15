/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_MSCP_TARGET_H
#define MSCPD_MSCP_TARGET_H

#include "mscpd/storage/backend.h"
#include "mscpd/mscp/unit_access.h"
#include "mscpd/mscp/drive.h"
#include "mscpd/wire/mscp.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Execution slots with generation-tagged handles. Waiting commands have no handle. */
#define MSCPD_MSCP_TARGET_MAX_COMMANDS 16U
#define MSCPD_MSCP_TARGET_MAX_UNITS 8U
/* OpenVMS stores sectors and tracks in bytes, cylinders in a word. */
#define MSCPD_MSCP_GEOMETRY_MAX_BLOCKS (UINT32_C(255) * 255U * 65535U)
#define MSCPD_MSCP_TARGET_MAX_UNIT_NUMBER UINT16_C(255)
#define MSCPD_MSCP_SLUN UINT16_C(0x4000)
#define MSCPD_MSCP_TARGET_MESSAGE_MAX 52U
/* A single READ, WRITE or COMP may span multiple storage and SCS operations. */
#define MSCPD_MSCP_MAX_DATA_BYTES (UINT32_C(16) * UINT32_C(1024) * UINT32_C(1024))

enum mscpd_mscp_target_status {
    MSCPD_MSCP_TARGET_OK = 0,
    MSCPD_MSCP_TARGET_INVALID,
    MSCPD_MSCP_TARGET_BAD_STATE,
    MSCPD_MSCP_TARGET_CAPACITY,
    MSCPD_MSCP_TARGET_PROTOCOL
};

enum mscpd_mscp_request_state {
    MSCPD_MSCP_REQUEST_FREE = 0,
    MSCPD_MSCP_REQUEST_STORAGE,
    MSCPD_MSCP_REQUEST_TRANSFER,
    MSCPD_MSCP_REQUEST_WRITE_READY
};

enum mscpd_mscp_action_type {
    MSCPD_MSCP_ACTION_SEND_END = 0,
    MSCPD_MSCP_ACTION_READ_STORAGE,
    MSCPD_MSCP_ACTION_READ_TRANSFER,
    MSCPD_MSCP_ACTION_CANCEL_STORAGE,
    MSCPD_MSCP_ACTION_CANCEL_TRANSFER,
    MSCPD_MSCP_ACTION_TERMINATE,
    MSCPD_MSCP_ACTION_FATAL,
    MSCPD_MSCP_ACTION_WRITE_TRANSFER,
    MSCPD_MSCP_ACTION_WRITE_STORAGE,
    MSCPD_MSCP_ACTION_SYNC_STORAGE,
    MSCPD_MSCP_ACTION_ERASE_STORAGE,
    MSCPD_MSCP_ACTION_WRITE_GROUP,
    MSCPD_MSCP_ACTION_RELEASE_WRITE,
    /* Fetch host memory for COMP or re-fetch after READ or durable WRITE. */
    MSCPD_MSCP_ACTION_COMPARE_TRANSFER,
    /* Compare a fresh unit read with the newly received host data. */
    MSCPD_MSCP_ACTION_COMPARE_STORAGE,
    MSCPD_MSCP_ACTION_SEND_ERROR_LOG
};

struct mscpd_mscp_request_handle {
    uint32_t slot;
    uint32_t generation;
};

struct mscpd_mscp_unit_config {
    uint16_t unit_number;
    uint16_t track;
    uint16_t group;
    uint16_t cylinder;
    uint32_t maximum_lbn;
    uint32_t media_identifier;
    uint32_t volume_serial;
    uint64_t unit_identifier;
    bool writable;
    bool removable;
};

struct mscpd_mscp_target_config {
    uint8_t maximum_commands; /* Concurrent execution slots. */
    uint8_t maximum_hosts;
    uint8_t allocation_class;
    uint8_t unit_count;
    uint16_t controller_timeout;
    uint64_t controller_identifier;
    struct mscpd_mscp_unit_config units[MSCPD_MSCP_TARGET_MAX_UNITS];
    uint16_t credits_per_host; /* Zero selects the default disk connection grant. */
};

struct mscpd_mscp_action {
    enum mscpd_mscp_action_type type;
    struct mscpd_mscp_host_handle host;
    struct mscpd_mscp_request_handle request;
    uint16_t unit;
    uint64_t storage_offset;
    uint32_t byte_count;
    bool verify;
    /* Continue with the buffer already owned by this request. */
    bool reuse_buffer;
    uint32_t remote_buffer_offset;
    uint32_t remote_buffer_name;
    uint32_t remote_connection;
    /* WRITE_GROUP lists the ready requests in disk submission order. */
    size_t group_count;
    /* READ_TRANSFER carries an END only on the last unverified chunk. */
    size_t message_size;
    union {
        struct mscpd_mscp_compare_log compare_log;
        struct mscpd_mscp_request_handle group[MSCPD_MSCP_TARGET_MAX_COMMANDS];
        uint8_t message[MSCPD_MSCP_TARGET_MESSAGE_MAX];
    };
};

typedef void (*mscpd_mscp_action_fn)(
    void *context,
    const struct mscpd_mscp_action *action
);

struct mscpd_mscp_request_info {
    struct mscpd_mscp_host_handle host;
    enum mscpd_mscp_request_state state;
    uint8_t opcode;
    uint32_t command_reference;
    uint16_t unit;
    uint32_t byte_count;
    uint32_t logical_block;
    uint32_t progress;
    bool abort_requested;
    bool end_committed;
};

struct mscpd_mscp_target;

struct mscpd_mscp_target_config mscpd_mscp_target_config_init(
    const uint8_t local_system_id[6],
    uint8_t allocation_class
);
/* HSC50 uses native disk addresses and requires distinct disk-class IDs. */
struct mscpd_mscp_target_config mscpd_mscp_target_config_hsc50(
    const uint8_t local_system_id[6], uint8_t allocation_class);
bool mscpd_mscp_target_config_add_hsc_disk(struct mscpd_mscp_target_config *config,
    const struct mscpd_mscp_unit_config *disk);
bool mscpd_mscp_target_config_add_unit(
    struct mscpd_mscp_target_config *config,
    uint16_t unit_number,
    uint32_t maximum_lbn,
    bool writable
);
bool mscpd_mscp_target_config_add_profiled_unit(
    struct mscpd_mscp_target_config *config,
    uint16_t unit_number,
    uint32_t maximum_lbn,
    bool writable,
    bool removable,
    const struct mscpd_drive_profile *drive
);
bool mscpd_mscp_target_config_add_unit_with_media(
    struct mscpd_mscp_target_config *config,
    uint16_t unit_number,
    uint32_t maximum_lbn,
    bool writable,
    bool removable
);
struct mscpd_mscp_target_config mscpd_mscp_target_ro_config(
    const uint8_t local_system_id[6],
    uint8_t allocation_class,
    uint32_t maximum_lbn
);
bool mscpd_mscp_target_config_valid(const struct mscpd_mscp_target_config *config);
enum mscpd_mscp_target_status mscpd_mscp_target_create(
    const struct mscpd_mscp_target_config *config,
    struct mscpd_mscp_target **result
);
void mscpd_mscp_target_destroy(struct mscpd_mscp_target *target);
enum mscpd_mscp_target_status mscpd_mscp_target_host_attach(
    struct mscpd_mscp_target *target,
    uint64_t host_identity,
    struct mscpd_mscp_host_handle *result
);
bool mscpd_mscp_target_host_busy(
    const struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host
);
enum mscpd_mscp_target_status mscpd_mscp_target_host_detach(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host,
    mscpd_mscp_action_fn action,
    void *action_context
);
enum mscpd_mscp_target_status mscpd_mscp_target_receive_host(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host,
    struct mscpd_span command,
    mscpd_mscp_action_fn action,
    void *action_context
);
/* Dispatch ready units in round-robin order. Commands on a writable
 * unit execute in arrival order across all attached hosts. */
enum mscpd_mscp_target_status mscpd_mscp_target_pump(
    struct mscpd_mscp_target *target,
    mscpd_mscp_action_fn action,
    void *action_context
);
enum mscpd_mscp_target_status mscpd_mscp_target_storage_complete(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_request_handle request,
    const struct mscpd_storage_result *result,
    mscpd_mscp_action_fn action,
    void *action_context
);
enum mscpd_mscp_target_status mscpd_mscp_target_transfer_complete(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_request_handle request,
    bool transferred,
    mscpd_mscp_action_fn action,
    void *action_context
);
/* the end was passed to SCS; ABORT/GTCMD no longer own the command,
 * but resources remain held until the final ACK or teardown. */
enum mscpd_mscp_target_status mscpd_mscp_target_commit_read_end(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_request_handle request
);
bool mscpd_mscp_target_request_info(
    const struct mscpd_mscp_target *target,
    struct mscpd_mscp_request_handle request,
    struct mscpd_mscp_request_info *result
);
size_t mscpd_mscp_target_outstanding(const struct mscpd_mscp_target *target);
bool mscpd_mscp_target_host_online(
    const struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host
);
/* Convert a configured disk number to the address used by this controller.
 * The disk command path still checks whether the requested unit exists. */
uint16_t mscpd_mscp_target_wire_unit(const struct mscpd_mscp_target *target,
    uint16_t unit_number);
/* Copy one unit's configuration, addressed by its wire unit number. */
/* Zero blocks marks the drive empty. Refuse while any host or I/O owns it. */
bool mscpd_mscp_target_set_removable_media(struct mscpd_mscp_target *target,
    uint16_t wire_unit, uint64_t blocks);
bool mscpd_mscp_target_unit_offline(const struct mscpd_mscp_target *target,
    uint16_t wire_unit);
bool mscpd_mscp_target_unit_config(
    const struct mscpd_mscp_target *target,
    uint16_t wire_unit,
    struct mscpd_mscp_unit_config *result
);
bool mscpd_mscp_target_host_unit_online(
    const struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host,
    uint16_t unit
);

#endif
