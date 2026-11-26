/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_WIRE_TMSCP_H
#define MSCPD_WIRE_TMSCP_H

#include "mscpd/wire/base.h"

#define MSCPD_TMSCP_BASIC_SIZE 12U
#define MSCPD_TMSCP_MAX_MESSAGE_SIZE 44U

struct mscpd_tmscp_header {
    uint32_t command_reference;
    uint16_t unit;
    uint16_t sequence_number;
    uint8_t opcode;
    uint8_t flags;
    uint16_t modifier_status;
};

struct mscpd_tmscp_stcon {
    uint16_t version;
    uint16_t controller_flags;
    uint16_t timeout;
    uint8_t software_revision;
    uint8_t hardware_revision;
    uint64_t identifier_or_time;
    uint32_t maximum_byte_count;
};

struct mscpd_tmscp_transfer {
    uint32_t byte_count;
    uint32_t buffer_offset;
    uint32_t buffer_name;
    uint32_t remote_connection;
    uint32_t position;
    uint32_t tape_record;
};

struct mscpd_tmscp_reposition {
    uint32_t record_count;
    uint32_t tape_mark_count;
};

struct mscpd_tmscp_command_status {
    uint32_t outstanding_reference;
    uint32_t command_status;
};

struct mscpd_tmscp_unit_name {
    uint32_t length;
    uint8_t name[28];
};

struct mscpd_tmscp_display {
    uint16_t item;
    uint16_t mode;
    uint8_t text[16];
};

struct mscpd_tmscp_unit_characteristics {
    uint16_t multiple_unit;
    uint16_t unit_flags;
    uint16_t tape_characteristics;
    uint16_t reserved;
    uint64_t unit_identifier;
    uint32_t media_identifier;
    uint16_t format;
    uint16_t speed;
    /* GTUNT uses these aliases at offsets 36 and 38. */
    uint16_t format_menu;
    uint8_t free_capacity;
    /* ONLINE/STUNT use these aliases at offsets 36 and 40. */
    uint32_t maximum_write_record;
    uint16_t noise_record;
};

struct mscpd_tmscp_message {
    struct mscpd_tmscp_header header;
    struct mscpd_tmscp_stcon stcon;
    struct mscpd_tmscp_transfer transfer;
    struct mscpd_tmscp_reposition reposition;
    struct mscpd_tmscp_command_status command_status;
    struct mscpd_tmscp_unit_name unit_name;
    struct mscpd_tmscp_display display;
    struct mscpd_tmscp_unit_characteristics unit_characteristics;
    size_t wire_size;
    bool is_end;
    bool is_attention;
    bool has_stcon;
    bool has_transfer;
    bool has_reposition;
    bool has_command_status;
    bool has_unit_name;
    bool has_display;
    bool has_unit_characteristics;
};

enum mscpd_wire_status mscpd_tmscp_decode(
    struct mscpd_span input,
    struct mscpd_tmscp_message *result,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_tmscp_encode(
    const struct mscpd_tmscp_message *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
);
const char *mscpd_tmscp_opcode_name(uint8_t opcode);

#endif
