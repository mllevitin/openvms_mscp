/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_TMSCP_TARGET_H
#define MSCPD_TMSCP_TARGET_H

#include "mscpd/wire/base.h"
#include "mscpd/tape/backend.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MSCPD_TMSCP_TARGET_MAX_UNITS 8U
#define MSCPD_TMSCP_TARGET_MAX_COMMANDS 8U
#define MSCPD_TMSCP_TARGET_MESSAGE_MAX 44U
#define MSCPD_TMSCP_SLUN UINT16_C(0x4000)

enum mscpd_tmscp_target_status {
    MSCPD_TMSCP_TARGET_OK = 0,
    MSCPD_TMSCP_TARGET_INVALID,
    MSCPD_TMSCP_TARGET_BAD_STATE,
    MSCPD_TMSCP_TARGET_CAPACITY,
    MSCPD_TMSCP_TARGET_PROTOCOL,
    MSCPD_TMSCP_TARGET_BUSY
};

enum mscpd_tmscp_action_type {
    MSCPD_TMSCP_ACTION_SEND_END = 0,
    MSCPD_TMSCP_ACTION_TERMINATE,
    MSCPD_TMSCP_ACTION_READ_TAPE,
    MSCPD_TMSCP_ACTION_READ_TRANSFER,
    MSCPD_TMSCP_ACTION_WRITE_TRANSFER,
    MSCPD_TMSCP_ACTION_WRITE_TAPE,
    MSCPD_TMSCP_ACTION_OPERATE_TAPE
};

enum mscpd_tmscp_tape_operation {
    MSCPD_TMSCP_TAPE_WRITE_MARKS = 0,
    MSCPD_TMSCP_TAPE_SPACE_RECORDS,
    MSCPD_TMSCP_TAPE_SPACE_MARKS,
    MSCPD_TMSCP_TAPE_REWIND,
    MSCPD_TMSCP_TAPE_ERASE,
    MSCPD_TMSCP_TAPE_SYNC,
    MSCPD_TMSCP_TAPE_UNLOAD
};

enum mscpd_tmscp_request_state {
    MSCPD_TMSCP_REQUEST_FREE = 0,
    MSCPD_TMSCP_REQUEST_TAPE,
    MSCPD_TMSCP_REQUEST_TRANSFER
};

struct mscpd_tmscp_request_handle {
    uint32_t slot;
    uint32_t generation;
};

struct mscpd_tmscp_unit_config {
    uint16_t unit_number;
    uint64_t unit_identifier;
    uint32_t media_identifier;
    uint32_t maximum_write_record;
    uint16_t format;
    uint16_t format_menu;
    uint16_t speed;
    uint16_t noise_record;
    bool writable;
    bool media_present;
    bool write_protected;
};

struct mscpd_tmscp_target_config {
    uint8_t allocation_class;
    uint16_t controller_timeout;
    uint32_t maximum_byte_count;
    uint64_t controller_identifier;
    uint8_t unit_count;
    struct mscpd_tmscp_unit_config units[MSCPD_TMSCP_TARGET_MAX_UNITS];
};

struct mscpd_tmscp_action {
    enum mscpd_tmscp_action_type type;
    struct mscpd_tmscp_request_handle request;
    uint64_t host_identity;
    uint16_t unit;
    uint32_t byte_count;
    uint32_t remote_buffer_offset;
    uint32_t remote_buffer_name;
    uint32_t remote_connection;
    enum mscpd_tmscp_tape_operation tape_operation;
    int32_t count;
    size_t message_size;
    uint8_t message[MSCPD_TMSCP_TARGET_MESSAGE_MAX];
};

struct mscpd_tmscp_request_info {
    uint64_t host_identity;
    enum mscpd_tmscp_request_state state;
    uint8_t opcode;
    uint16_t unit;
    uint32_t byte_count;
};

typedef void (*mscpd_tmscp_action_fn)(
    void *context,
    const struct mscpd_tmscp_action *action
);

struct mscpd_tmscp_target;

struct mscpd_tmscp_target_config mscpd_tmscp_target_config_init(
    const uint8_t local_system_id[6],
    uint8_t allocation_class
);
bool mscpd_tmscp_target_config_add_unit(
    struct mscpd_tmscp_target_config *config,
    uint16_t unit_number,
    bool writable,
    bool media_present,
    bool write_protected
);
bool mscpd_tmscp_target_config_valid(
    const struct mscpd_tmscp_target_config *config
);
enum mscpd_tmscp_target_status mscpd_tmscp_target_create(
    const struct mscpd_tmscp_target_config *config,
    struct mscpd_tmscp_target **target
);
void mscpd_tmscp_target_destroy(struct mscpd_tmscp_target *target);
bool mscpd_tmscp_target_host_busy(
    const struct mscpd_tmscp_target *target,
    uint64_t host_identity
);
enum mscpd_tmscp_target_status mscpd_tmscp_target_host_detach(
    struct mscpd_tmscp_target *target,
    uint64_t host_identity
);
enum mscpd_tmscp_target_status mscpd_tmscp_target_receive(
    struct mscpd_tmscp_target *target,
    uint64_t host_identity,
    struct mscpd_span command,
    mscpd_tmscp_action_fn action,
    void *action_context
);
enum mscpd_tmscp_target_status mscpd_tmscp_target_tape_complete(
    struct mscpd_tmscp_target *target,
    struct mscpd_tmscp_request_handle request,
    const struct mscpd_tape_result *result,
    mscpd_tmscp_action_fn action,
    void *action_context
);
enum mscpd_tmscp_target_status mscpd_tmscp_target_transfer_complete(
    struct mscpd_tmscp_target *target,
    struct mscpd_tmscp_request_handle request,
    bool transferred,
    mscpd_tmscp_action_fn action,
    void *action_context
);
bool mscpd_tmscp_target_request_info(
    const struct mscpd_tmscp_target *target,
    struct mscpd_tmscp_request_handle request,
    struct mscpd_tmscp_request_info *result
);
size_t mscpd_tmscp_target_outstanding(
    const struct mscpd_tmscp_target *target
);

#endif
