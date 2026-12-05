/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_WIRE_MSCP_H
#define MSCPD_WIRE_MSCP_H

#include "mscpd/wire/base.h"

#define MSCPD_MSCP_BASIC_SIZE 12U
#define MSCPD_MSCP_TRANSFER_SIZE 32U
#define MSCPD_MSCP_MAX_MESSAGE_SIZE 52U

#define MSCPD_MSCP_CF_THIS UINT16_C(0x0010)
#define MSCPD_MSCP_CF_OTHER UINT16_C(0x0020)
#define MSCPD_MSCP_EF_ERLOG UINT8_C(0x20)
#define MSCPD_MSCP_LF_CONT UINT8_C(0x40)
#define MSCPD_MSCP_LF_SQNRS UINT8_C(0x01)

/* Compare Error datagrams describe a failed verification attempt. */
struct mscpd_mscp_compare_log {
    uint32_t command_reference;
    uint16_t unit;
    uint16_t sequence;
    uint64_t controller_id;
    uint64_t unit_id;
    uint32_t volume_serial;
    uint32_t lbn;
    uint16_t multiunit;
    uint8_t controller_software;
    uint8_t controller_hardware;
    uint8_t unit_software;
    uint8_t attempt;
    bool continuing;
};

enum mscpd_wire_status mscpd_mscp_encode_compare_log(
    const struct mscpd_mscp_compare_log *log, bool sequence_reset,
    struct mscpd_mut_span output, size_t *written, struct mscpd_wire_error *error);

struct mscpd_mscp_header {
    uint32_t command_reference;
    uint16_t unit;
    uint16_t sequence_number;
    uint8_t opcode;
    uint8_t flags;
    uint16_t modifier_status;
};

struct mscpd_mscp_transfer {
    uint32_t byte_count;
    uint32_t buffer_offset;
    uint32_t buffer_name;
    uint32_t remote_connection;
    uint32_t logical_block;
};

struct mscpd_mscp_stcon {
    uint16_t version;
    uint16_t controller_flags;
    uint16_t timeout;
    uint8_t software_revision;
    uint8_t hardware_revision;
    uint64_t identifier_or_time;
};

struct mscpd_mscp_unit_characteristics {
    uint16_t multiple_unit;
    uint16_t unit_flags;
    uint16_t tape_characteristics;
    uint64_t unit_identifier;
    uint32_t media_identifier;
    uint16_t shadow_unit;
    uint16_t copy_shadow_status;
    uint16_t track;
    uint16_t group;
    uint16_t cylinder;
    uint8_t software_revision;
    uint8_t hardware_revision;
    uint16_t replacement_table_size;
    uint8_t replacement_blocks_per_track;
    uint8_t replacement_table_copies;
    uint16_t load_available;
    uint32_t unit_size;
    uint32_t volume_serial;
};

struct mscpd_mscp_message {
    struct mscpd_mscp_header header;
    struct mscpd_mscp_transfer transfer;
    struct mscpd_mscp_stcon stcon;
    struct mscpd_mscp_unit_characteristics unit_characteristics;
    size_t wire_size;
    bool is_end;
    bool is_attention;
    bool has_transfer;
    bool has_stcon;
    bool has_unit_characteristics;
};

enum mscpd_wire_status mscpd_mscp_decode(
    struct mscpd_span input,
    struct mscpd_mscp_message *result,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_mscp_encode(
    const struct mscpd_mscp_message *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
);
const char *mscpd_mscp_opcode_name(uint8_t opcode);

#endif
