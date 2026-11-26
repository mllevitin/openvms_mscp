/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/wire/tmscp.h"

#include <string.h>

struct opcode_size {
    uint8_t opcode;
    uint8_t command_size;
    uint8_t end_size;
};

/* VMS 7.3 TMSCP read-only length table, TMSCP.MAR source lines
 * 11594-11607. Entries absent from that table are rejected. */
static const struct opcode_size opcode_sizes[] = {
    {0x01U, 16U, 16U}, {0x02U, 16U, 20U}, {0x03U, 12U, 44U},
    {0x04U, 32U, 32U}, {0x06U, 32U, 32U}, {0x07U, 12U, 44U},
    {0x08U, 12U, 12U},
    {0x09U, 36U, 44U}, {0x0aU, 36U, 44U}, {0x0bU, 12U, 12U},
    {0x10U, 16U, 36U}, {0x12U, 12U, 12U}, {0x13U, 12U, 32U},
    {0x16U, 12U, 12U}, {0x20U, 28U, 36U}, {0x21U, 28U, 36U},
    {0x22U, 28U, 36U}, {0x24U, 12U, 32U}, {0x25U, 20U, 32U}
};

static enum mscpd_wire_status fail(
    enum mscpd_wire_status status,
    size_t offset,
    struct mscpd_wire_error *error
)
{
    if (error != NULL) {
        error->status = status;
        error->offset = offset;
    }
    return status;
}

static const struct opcode_size *find_opcode(uint8_t opcode)
{
    size_t index;

    for (index = 0U; index < sizeof(opcode_sizes) / sizeof(opcode_sizes[0]);
        ++index) {
        if (opcode_sizes[index].opcode == opcode) {
            return &opcode_sizes[index];
        }
    }
    return NULL;
}

static enum mscpd_wire_status validate_shape(
    uint8_t opcode,
    bool is_end,
    size_t wire_size,
    struct mscpd_wire_error *error
)
{
    const struct opcode_size *entry = find_opcode(opcode);
    size_t expected;

    if (entry == NULL) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 8U, error);
    }
    expected = is_end ? entry->end_size : entry->command_size;
    /* The table gives the meaningful size, while MSCP$K_MXCMDLEN is 36.
     * VAX/VMS V7.3 was observed sending 36 bytes for STCON, GTUNT, GTUNM,
     * ONLINE, STUNT, DISPLAY, REPOSITION, READ and AVAILABLE. */
    if (!is_end && wire_size == 36U && expected <= 36U) {
        return MSCPD_WIRE_OK;
    }
    /* OpenVMS Alpha V8.4 was observed sending this intermediate GTUNT form. */
    if (!is_end && opcode == 0x03U
        && wire_size == 28U) {
        return MSCPD_WIRE_OK;
    }
    /* An ICMD response can include the original 36-byte DISPLAY command. */
    if (is_end && opcode == 0x06U && wire_size == 36U) {
        return MSCPD_WIRE_OK;
    }
    if (wire_size < expected) {
        return fail(MSCPD_WIRE_TRUNCATED, wire_size, error);
    }
    if (wire_size != expected) {
        return fail(MSCPD_WIRE_INVALID, expected, error);
    }
    return MSCPD_WIRE_OK;
}

static bool transfer_opcode(uint8_t opcode)
{
    return opcode == 0x20U || opcode == 0x21U || opcode == 0x22U;
}

static bool position_end_opcode(uint8_t opcode)
{
    /* TMSCP server completion paths write MSCP$L_POSITION at offset 28 for
     * WRITM and REPOS (TMSCP.MAR source lines 16487-16504, 17075-17091). */
    return opcode == 0x24U || opcode == 0x25U;
}

static bool unit_opcode(uint8_t opcode, bool is_end)
{
    return (is_end && (opcode == 0x03U
            || opcode == 0x09U || opcode == 0x0aU))
        || (!is_end && (opcode == 0x09U || opcode == 0x0aU));
}

static bool unit_name_opcode(uint8_t opcode, bool is_end)
{
    return is_end && opcode == 0x07U;
}

static bool display_opcode(uint8_t opcode)
{
    return opcode == 0x06U;
}

enum mscpd_wire_status mscpd_tmscp_decode(
    struct mscpd_span input,
    struct mscpd_tmscp_message *result,
    struct mscpd_wire_error *error
)
{
    struct mscpd_tmscp_message temporary;
    enum mscpd_wire_status status;
    uint8_t opcode_raw;

    if (result == NULL || (input.data == NULL && input.size != 0U)) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (input.size < MSCPD_TMSCP_BASIC_SIZE) {
        return fail(MSCPD_WIRE_TRUNCATED, input.size, error);
    }
    if (input.size > MSCPD_TMSCP_MAX_MESSAGE_SIZE) {
        return fail(MSCPD_WIRE_INVALID, MSCPD_TMSCP_MAX_MESSAGE_SIZE, error);
    }
    memset(&temporary, 0, sizeof(temporary));
    opcode_raw = input.data[8];
    temporary.is_end = (opcode_raw & UINT8_C(0x80)) != 0U;
    temporary.is_attention = !temporary.is_end
        && (opcode_raw & UINT8_C(0x40)) != 0U;
    temporary.header.opcode = opcode_raw & UINT8_C(0x3f);
    if (temporary.is_attention) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 8U, error);
    }
    if (!temporary.is_end && input.data[9] != 0U) {
        return fail(MSCPD_WIRE_INVALID, 9U, error);
    }
    status = validate_shape(temporary.header.opcode, temporary.is_end,
        input.size, error);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    (void)mscpd_wire_read_le32(input, 0U,
        &temporary.header.command_reference);
    (void)mscpd_wire_read_le16(input, 4U, &temporary.header.unit);
    (void)mscpd_wire_read_le16(input, 6U,
        &temporary.header.sequence_number);
    temporary.header.flags = input.data[9];
    (void)mscpd_wire_read_le16(input, 10U,
        &temporary.header.modifier_status);

    if (!temporary.is_end) {
        const struct opcode_size *shape = find_opcode(temporary.header.opcode);
        size_t index;

        for (index = shape->command_size; index < input.size; ++index) {
            if (input.data[index] != 0U) {
                return fail(MSCPD_WIRE_INVALID, index, error);
            }
        }
    }

    if (temporary.header.opcode == 0x04U) {
        temporary.has_stcon = true;
        (void)mscpd_wire_read_le16(input, 12U, &temporary.stcon.version);
        (void)mscpd_wire_read_le16(input, 14U,
            &temporary.stcon.controller_flags);
        (void)mscpd_wire_read_le16(input, 16U, &temporary.stcon.timeout);
        temporary.stcon.software_revision = input.data[18];
        temporary.stcon.hardware_revision = input.data[19];
        (void)mscpd_wire_read_le64(input, 20U,
            &temporary.stcon.identifier_or_time);
        (void)mscpd_wire_read_le32(input, 28U,
            &temporary.stcon.maximum_byte_count);
    }
    if (transfer_opcode(temporary.header.opcode)) {
        temporary.has_transfer = true;
        (void)mscpd_wire_read_le32(input, 12U,
            &temporary.transfer.byte_count);
        (void)mscpd_wire_read_le32(input, 16U,
            &temporary.transfer.buffer_offset);
        (void)mscpd_wire_read_le32(input, 20U,
            &temporary.transfer.buffer_name);
        (void)mscpd_wire_read_le32(input, 24U,
            &temporary.transfer.remote_connection);
        if (input.size >= 32U) {
            (void)mscpd_wire_read_le32(input, 28U,
                &temporary.transfer.position);
        }
        if (temporary.is_end) {
            (void)mscpd_wire_read_le32(input, 32U,
                &temporary.transfer.tape_record);
        }
    }
    if (temporary.header.opcode == 0x25U) {
        temporary.has_reposition = true;
        (void)mscpd_wire_read_le32(input, 12U,
            &temporary.reposition.record_count);
        (void)mscpd_wire_read_le32(input, 16U,
            &temporary.reposition.tape_mark_count);
    }
    if (temporary.header.opcode == 0x02U) {
        temporary.has_command_status = true;
        (void)mscpd_wire_read_le32(input, 12U,
            &temporary.command_status.outstanding_reference);
        if (temporary.is_end) {
            (void)mscpd_wire_read_le32(input, 16U,
                &temporary.command_status.command_status);
        }
    }
    if (temporary.is_end && position_end_opcode(temporary.header.opcode)) {
        (void)mscpd_wire_read_le32(input, 28U,
            &temporary.transfer.position);
    }
    if (unit_name_opcode(temporary.header.opcode, temporary.is_end)) {
        temporary.has_unit_name = true;
        (void)mscpd_wire_read_le32(input, 12U,
            &temporary.unit_name.length);
        if (temporary.unit_name.length > sizeof(temporary.unit_name.name)) {
            return fail(MSCPD_WIRE_INVALID, 12U, error);
        }
        memcpy(temporary.unit_name.name, input.data + 16U,
            sizeof(temporary.unit_name.name));
    }
    if (display_opcode(temporary.header.opcode)) {
        temporary.has_display = true;
        (void)mscpd_wire_read_le16(input, 12U, &temporary.display.item);
        (void)mscpd_wire_read_le16(input, 14U, &temporary.display.mode);
        memcpy(temporary.display.text, input.data + 16U,
            sizeof(temporary.display.text));
    }
    if (unit_opcode(temporary.header.opcode, temporary.is_end)) {
        temporary.has_unit_characteristics = true;
        (void)mscpd_wire_read_le16(input, 12U,
            &temporary.unit_characteristics.multiple_unit);
        (void)mscpd_wire_read_le16(input, 14U,
            &temporary.unit_characteristics.unit_flags);
        (void)mscpd_wire_read_le16(input, 16U,
            &temporary.unit_characteristics.tape_characteristics);
        (void)mscpd_wire_read_le16(input, 18U,
            &temporary.unit_characteristics.reserved);
        (void)mscpd_wire_read_le64(input, 20U,
            &temporary.unit_characteristics.unit_identifier);
        (void)mscpd_wire_read_le32(input, 28U,
            &temporary.unit_characteristics.media_identifier);
        (void)mscpd_wire_read_le16(input, 32U,
            &temporary.unit_characteristics.format);
        (void)mscpd_wire_read_le16(input, 34U,
            &temporary.unit_characteristics.speed);
        if (temporary.is_end && (temporary.header.opcode == 0x03U
                || temporary.header.opcode == 0x07U)) {
            (void)mscpd_wire_read_le16(input, 36U,
                &temporary.unit_characteristics.format_menu);
            temporary.unit_characteristics.free_capacity = input.data[38];
        } else if (temporary.is_end) {
            (void)mscpd_wire_read_le32(input, 36U,
                &temporary.unit_characteristics.maximum_write_record);
            (void)mscpd_wire_read_le16(input, 40U,
                &temporary.unit_characteristics.noise_record);
        }
    }
    temporary.wire_size = input.size;
    *result = temporary;
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_tmscp_encode(
    const struct mscpd_tmscp_message *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
)
{
    uint8_t bytes[MSCPD_TMSCP_MAX_MESSAGE_SIZE];
    struct mscpd_mut_span temporary = {bytes, sizeof(bytes)};
    enum mscpd_wire_status status;
    bool expects_unit;
    bool expects_unit_name;
    bool expects_display;

    if (value == NULL || (output.data == NULL && output.size != 0U)) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (value->is_attention) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 8U, error);
    }
    status = validate_shape(value->header.opcode, value->is_end,
        value->wire_size, error);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (output.size < value->wire_size) {
        return fail(MSCPD_WIRE_NO_SPACE, output.size, error);
    }
    if ((!value->is_end && value->header.flags != 0U)
        || ((value->header.opcode == 0x04U) != value->has_stcon)
        || (transfer_opcode(value->header.opcode) != value->has_transfer)
        || ((value->header.opcode == 0x25U) != value->has_reposition)
        || ((value->header.opcode == 0x02U) != value->has_command_status)) {
        return fail(MSCPD_WIRE_INVALID, 9U, error);
    }
    expects_unit = unit_opcode(value->header.opcode, value->is_end);
    expects_unit_name = unit_name_opcode(value->header.opcode, value->is_end);
    expects_display = display_opcode(value->header.opcode);
    if (expects_unit != value->has_unit_characteristics
        || expects_unit_name != value->has_unit_name
        || expects_display != value->has_display
        || (value->has_unit_name
            && value->unit_name.length > sizeof(value->unit_name.name))) {
        return fail(MSCPD_WIRE_INVALID, 12U, error);
    }
    memset(bytes, 0, sizeof(bytes));
    (void)mscpd_wire_write_le32(temporary, 0U,
        value->header.command_reference);
    (void)mscpd_wire_write_le16(temporary, 4U, value->header.unit);
    (void)mscpd_wire_write_le16(temporary, 6U,
        value->header.sequence_number);
    bytes[8] = value->header.opcode
        | (value->is_end ? UINT8_C(0x80) : UINT8_C(0));
    bytes[9] = value->header.flags;
    (void)mscpd_wire_write_le16(temporary, 10U,
        value->header.modifier_status);
    if (value->has_stcon) {
        (void)mscpd_wire_write_le16(temporary, 12U, value->stcon.version);
        (void)mscpd_wire_write_le16(temporary, 14U,
            value->stcon.controller_flags);
        (void)mscpd_wire_write_le16(temporary, 16U, value->stcon.timeout);
        bytes[18] = value->stcon.software_revision;
        bytes[19] = value->stcon.hardware_revision;
        (void)mscpd_wire_write_le64(temporary, 20U,
            value->stcon.identifier_or_time);
        (void)mscpd_wire_write_le32(temporary, 28U,
            value->stcon.maximum_byte_count);
    }
    if (value->has_transfer) {
        (void)mscpd_wire_write_le32(temporary, 12U,
            value->transfer.byte_count);
        (void)mscpd_wire_write_le32(temporary, 16U,
            value->transfer.buffer_offset);
        (void)mscpd_wire_write_le32(temporary, 20U,
            value->transfer.buffer_name);
        (void)mscpd_wire_write_le32(temporary, 24U,
            value->transfer.remote_connection);
        if (value->wire_size >= 32U) {
            (void)mscpd_wire_write_le32(temporary, 28U,
                value->transfer.position);
        }
        if (value->is_end) {
            (void)mscpd_wire_write_le32(temporary, 32U,
                value->transfer.tape_record);
        }
    }
    if (value->has_reposition) {
        (void)mscpd_wire_write_le32(temporary, 12U,
            value->reposition.record_count);
        (void)mscpd_wire_write_le32(temporary, 16U,
            value->reposition.tape_mark_count);
    }
    if (value->has_command_status) {
        (void)mscpd_wire_write_le32(temporary, 12U,
            value->command_status.outstanding_reference);
        if (value->is_end) {
            (void)mscpd_wire_write_le32(temporary, 16U,
                value->command_status.command_status);
        }
    }
    if (value->is_end && position_end_opcode(value->header.opcode)) {
        (void)mscpd_wire_write_le32(temporary, 28U,
            value->transfer.position);
    }
    if (value->has_unit_name) {
        (void)mscpd_wire_write_le32(temporary, 12U,
            value->unit_name.length);
        memcpy(bytes + 16U, value->unit_name.name,
            sizeof(value->unit_name.name));
    }
    if (value->has_display) {
        (void)mscpd_wire_write_le16(temporary, 12U, value->display.item);
        (void)mscpd_wire_write_le16(temporary, 14U, value->display.mode);
        memcpy(bytes + 16U, value->display.text,
            sizeof(value->display.text));
    }
    if (value->has_unit_characteristics) {
        (void)mscpd_wire_write_le16(temporary, 12U,
            value->unit_characteristics.multiple_unit);
        (void)mscpd_wire_write_le16(temporary, 14U,
            value->unit_characteristics.unit_flags);
        (void)mscpd_wire_write_le16(temporary, 16U,
            value->unit_characteristics.tape_characteristics);
        (void)mscpd_wire_write_le16(temporary, 18U,
            value->unit_characteristics.reserved);
        (void)mscpd_wire_write_le64(temporary, 20U,
            value->unit_characteristics.unit_identifier);
        (void)mscpd_wire_write_le32(temporary, 28U,
            value->unit_characteristics.media_identifier);
        (void)mscpd_wire_write_le16(temporary, 32U,
            value->unit_characteristics.format);
        (void)mscpd_wire_write_le16(temporary, 34U,
            value->unit_characteristics.speed);
        if (value->is_end && (value->header.opcode == 0x03U
                || value->header.opcode == 0x07U)) {
            (void)mscpd_wire_write_le16(temporary, 36U,
                value->unit_characteristics.format_menu);
            bytes[38] = value->unit_characteristics.free_capacity;
        } else if (value->is_end) {
            (void)mscpd_wire_write_le32(temporary, 36U,
                value->unit_characteristics.maximum_write_record);
            (void)mscpd_wire_write_le16(temporary, 40U,
                value->unit_characteristics.noise_record);
        }
    }
    memcpy(output.data, bytes, value->wire_size);
    return fail(MSCPD_WIRE_OK, 0U, error);
}

const char *mscpd_tmscp_opcode_name(uint8_t opcode)
{
    switch (opcode) {
    case 0x01U: return "ABORT";
    case 0x02U: return "GTCMD";
    case 0x03U: return "GTUNT";
    case 0x04U: return "STCON";
    case 0x06U: return "DSPLY";
    case 0x07U: return "GTUNM";
    case 0x08U: return "AVAIL";
    case 0x09U: return "ONLIN";
    case 0x0aU: return "STUNT";
    case 0x0bU: return "DTACP";
    case 0x10U: return "ACCESS";
    case 0x12U: return "ERASE";
    case 0x13U: return "FLUSH";
    case 0x16U: return "ERGAP";
    case 0x20U: return "COMP";
    case 0x21U: return "READ";
    case 0x22U: return "WRITE";
    case 0x24U: return "WRITM";
    case 0x25U: return "REPOS";
    default: return "UNKNOWN";
    }
}
